#include "../VulkanRuntimeGenerationController.h"
#include "../VulkanVideoDiagnosticMode.h"
#include "VulkanNativeGraphTestFixture.h"
#include "VulkanNativeRuntimeTestUtilities.h"
#include "VulkanRuntimeExecutionAuthorityTestAccess.h"
#include "VulkanRuntimeGenerationControllerTestAccess.h"
#include "cores/VideoPlayer/DVDClock.h"
#include "cores/VideoPlayer/PresentationTargetAuthority.h"
#include "cores/VideoPlayer/VideoColorPolicySnapshots.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "utils/VideoDiagnosticControl.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"
#include "windowing/wayland/VulkanGamescopePresentedPredecessorPolicy.h"
#include "windowing/wayland/WaylandRuntimeStateProtocol.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"

#include <algorithm>
#include <cmath>
#include <deque>
#include <iterator>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN;

namespace
{
// Failure context for a replacement that did not reach CURRENT: why the controller waited, what it
// still holds, and how many further passes it needs. Streamed only when the assertion fails.
std::string DescribeReplacementWait(VulkanRuntimeGenerationController& controller)
{
  using Access = KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess;
  std::ostringstream out;
  const char* reason = Access::LastProgressFailureReason(controller);
  out << "reason=" << (reason ? reason : "none")
      << " state=" << static_cast<int>(controller.CurrentState()) << " activationPhase="
      << (controller.ActivationPhase() ? static_cast<int>(*controller.ActivationPhase()) : -1)
      << " transaction=" << Access::HasActivationTransaction(controller)
      << " stagedSuccessor="
      << (Access::StagedSuccessorCandidateIncludingStale(controller) != nullptr)
      << " retainedPredecessor=" << (Access::RetainedPredecessorRuntime(controller) != nullptr)
      << " passes:";
  for (unsigned int pass = 0; pass < 8; ++pass)
  {
    const auto progress = controller.Progress();
    reason = Access::LastProgressFailureReason(controller);
    out << ' ' << static_cast<int>(progress) << '/' << (reason ? reason : "none");
    if (progress == VulkanRuntimeGenerationProgress::CURRENT)
      break;
  }
  return out.str();
}
unsigned int g_failOutputImageCreateCalls{};

std::optional<KODI::VIDEO::PresentationTargetIdentity> MakeTestPqPresentationIdentity(
    const VulkanNativeRuntimeSnapshot& snapshot,
    KODI::VIDEO::OutputColorRange range)
{
  using namespace KODI::VIDEO;
  PresentationTargetOutputProjection output;
  output.surfaceEncoding = OutputSurfaceEncoding::PQ;
  output.primaries = OutputColorPrimaries::BT2020;
  output.transfer = OutputColorTransfer::PQ;
  output.range = range;
  output.targetEncoding = OutputEncoding::PQ_BT2020;
  const auto formatAlpha = BuildPresentationTargetFormatAlphaRequirements(output);
  if (!formatAlpha)
    return std::nullopt;
  return BuildPresentationTargetIdentity(snapshot.surfaceIdentity, snapshot.drawableGeneration,
                                         output, *formatAlpha);
}

struct VideoPreparationTestApiState
{
  pl_log_t log{};
  pl_vulkan_t vulkan{};
  pl_gpu_t gpu{};
  pl_fmt_t formats[2]{};
  pl_tex_t textures[2]{};
  uintptr_t rendererToken{0xA71};
  VkSemaphore semaphore{reinterpret_cast<VkSemaphore>(0xA72)};
  unsigned int wrappedTargets{};
};

VideoPreparationTestApiState* g_videoPreparationTestApiState{};

pl_log VideoPreparationCreateLog(int, const pl_log_params*)
{
  return &g_videoPreparationTestApiState->log;
}
void VideoPreparationDestroyLog(pl_log*) {}
pl_vulkan VideoPreparationImportVulkan(pl_log, const pl_vulkan_import_params*)
{
  g_videoPreparationTestApiState->vulkan.gpu = &g_videoPreparationTestApiState->gpu;
  return &g_videoPreparationTestApiState->vulkan;
}
void VideoPreparationDestroyVulkan(pl_vulkan*) {}
pl_tex VideoPreparationWrapTarget(pl_gpu, const pl_vulkan_wrap_params* params)
{
  auto& state = *g_videoPreparationTestApiState;
  if (!params || state.wrappedTargets >= 2)
    return nullptr;
  const auto index = state.wrappedTargets++;
  auto& format = state.formats[index];
  format = {};
  format.type = PL_FMT_FLOAT;
  format.num_components = 4;
  format.num_planes = 0;
  format.component_depth[0] = 16;
  format.component_depth[1] = 16;
  format.component_depth[2] = 16;
  format.component_depth[3] = 16;
  format.sample_order[0] = 0;
  format.sample_order[1] = 1;
  format.sample_order[2] = 2;
  format.sample_order[3] = 3;
  format.opaque = false;
  format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
  auto& texture = state.textures[index];
  texture.params.w = params->width;
  texture.params.h = params->height;
  texture.params.format = &format;
  texture.params.renderable = true;
  texture.params.sampleable = true;
  return &texture;
}
void VideoPreparationDestroyTexture(pl_gpu, pl_tex* texture)
{
  if (texture)
    *texture = nullptr;
}
void VideoPreparationReleaseTarget(pl_gpu, const pl_vulkan_release_params*) {}
bool VideoPreparationHoldTarget(pl_gpu, const pl_vulkan_hold_params* params)
{
  if (!params || !params->out_layout)
    return false;
  *params->out_layout = VK_IMAGE_LAYOUT_GENERAL;
  return true;
}
pl_renderer VideoPreparationCreateRenderer(pl_log, pl_gpu)
{
  return reinterpret_cast<pl_renderer>(&g_videoPreparationTestApiState->rendererToken);
}
void VideoPreparationDestroyRenderer(pl_renderer* renderer)
{
  if (renderer)
    *renderer = nullptr;
}
bool VideoPreparationRender(pl_renderer, const pl_frame*, const pl_frame*,
                            const pl_render_params*)
{
  return true;
}
void VideoPreparationFlush(pl_gpu) {}
VkSemaphore VideoPreparationCreateSemaphore(pl_gpu, const pl_vulkan_sem_params*)
{
  return g_videoPreparationTestApiState->semaphore;
}
void VideoPreparationDestroySemaphore(pl_gpu, VkSemaphore* semaphore)
{
  if (semaphore)
    *semaphore = VK_NULL_HANDLE;
}

VulkanLibplaceboProducerBundleRequest VideoPreparationVideoRequest()
{
  VulkanLibplaceboProducerBundleRequest request;
  request.backendApi = {VideoPreparationCreateLog, VideoPreparationDestroyLog,
                        VideoPreparationImportVulkan, VideoPreparationDestroyVulkan};
  request.targetApi = {TEST::ImageApi(), VideoPreparationWrapTarget,
                       VideoPreparationDestroyTexture, VideoPreparationReleaseTarget,
                       VideoPreparationHoldTarget};
  request.rendererApi = {VideoPreparationCreateRenderer, VideoPreparationDestroyRenderer,
                         VideoPreparationRender, nullptr};
  request.completionProviderApi = {VideoPreparationFlush};
  request.executionApi = {VideoPreparationFlush, VideoPreparationCreateSemaphore,
                          VideoPreparationDestroySemaphore};
  return request;
}

VKAPI_ATTR VkResult VKAPI_CALL FailOutputImageCreate(VkDevice,
                                                      const VkImageCreateInfo*,
                                                      const VkAllocationCallbacks*,
                                                      VkImage*)
{
  ++g_failOutputImageCreateCalls;
  return VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

struct StagedPqDescriptionFacts
{
  unsigned int setImageDescriptionCalls{};
  unsigned int surfaceCommitCalls{};
  unsigned int destroyCalls{};
};

class StagedPqDescriptionOwnerExecutor final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionOwnerExecutor
{
public:
  using Task = KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTask;

  KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult Enqueue(
      Task task) override
  {
    if (!task.execute || !task.reconcile)
      return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::INVALID_TASK;
    ++enqueueCalls;
    if (nextEnqueueResult)
    {
      const auto result = *nextEnqueueResult;
      nextEnqueueResult.reset();
      if (result != KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED)
        return result;
    }
    if (deferTasks)
    {
      pending.emplace_back(std::move(task));
      return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
    }
    task.execute();
    return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::ACCEPTED;
  }

  void DrainOne()
  {
    if (pending.empty())
      return;
    auto task = std::move(pending.front());
    pending.pop_front();
    try
    {
      task.execute();
    }
    catch (...)
    {
      task.reconcile();
    }
    ++executedTasks;
  }

  bool deferTasks{};
  std::optional<KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult>
      nextEnqueueResult;
  size_t enqueueCalls{};
  size_t executedTasks{};
  std::deque<Task> pending;
};

class StagedPqDescriptionResource final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationResource
{
public:
  explicit StagedPqDescriptionResource(std::shared_ptr<StagedPqDescriptionFacts> facts)
    : m_facts(std::move(facts))
  {
  }

  void ArmCallbacks() override {}
  bool AttachOnOwnerThread() override
  {
    ++m_facts->setImageDescriptionCalls;
    ++m_facts->surfaceCommitCalls;
    return true;
  }
  bool RestoreOnOwnerThread() override
  {
    ++m_facts->setImageDescriptionCalls;
    ++m_facts->surfaceCommitCalls;
    return true;
  }
  void DestroyOnOwnerThread() override { ++m_facts->destroyCalls; }
  bool ReleaseAfterTerminalFailure() override { return false; }

private:
  std::shared_ptr<StagedPqDescriptionFacts> m_facts;
};

class StagedPqDescriptionBackend final
  : public KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationBackend
{
public:
  using Callback = KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationCallback;
  using Snapshot = KODI::WINDOWING::WAYLAND::WaylandImageDescriptionPreparationSnapshot;

  std::shared_ptr<KODI::WINDOWING::WAYLAND::IWaylandImageDescriptionPreparationResource> Create(
      const Snapshot&, const Callback& callback) override
  {
    callbacks.push_back(callback);
    facts.push_back(std::make_shared<StagedPqDescriptionFacts>());
    return std::make_shared<StagedPqDescriptionResource>(facts.back());
  }

  std::vector<Callback> callbacks;
  std::vector<std::shared_ptr<StagedPqDescriptionFacts>> facts;
};

KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult MakeLatestStagedPqDescriptionReady(
    StagedPqDescriptionBackend& backend)
{
  if (backend.callbacks.empty())
    return KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult::OWNER_EXPIRED;
  return backend.callbacks.back().Ready();
}

KODI::VIDEO::VideoColorPolicySnapshots EnvironmentCandidate(float guiWhiteNits)
{
  KODI::VIDEO::VideoColorPolicySnapshots candidate;
  candidate.renderer.sourceImport = KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  candidate.display.capabilityQueryStatus = DisplayCapabilityQueryStatus::AVAILABLE;
  candidate.display.pqBt2020 = true;
  candidate.hasOutputEnvironment = true;
  candidate.outputEnvironment.rangeStatus = KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.range = KODI::VIDEO::OutputColorRange::FULL;
  candidate.outputEnvironment.guiReferenceWhiteStatus =
      KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  candidate.outputEnvironment.guiReferenceWhiteNits = guiWhiteNits;
  candidate.outputEnvironment.guiReferenceWhiteProvenance =
      KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY;
  return candidate;
}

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
  std::vector<VulkanRuntimeBundle*> retiredResourceProgressOwners;
  std::vector<uint64_t> builds;
  std::vector<VulkanNativeRuntimeRecipe> builtRecipes;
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
  unsigned int runtimeExecutionWithdrawnCalls{};
  VulkanRuntimeExecutionAuthority::RecordHandle withdrawnExecutionRecord;
  bool shutdownDuringNextBuild{};
  bool shutdownDuringNextHostCommit{};
  bool holdRetiredResources{};
  const VulkanRuntimeBundle* failRetiredResourcesFor{};
  bool ownerTaskPending{};
  bool ownerTaskCompletesBeforeWait{};
  bool outputTransitionPending{};
  bool allowActiveSuccessorPreparation{};
  bool nativeDisplayMutationInProgress{};
  unsigned int failedPreparationCancellationCalls{};
  bool failedPreparationCancellationReady{true};
  std::optional<VulkanVideoOutputPreparationIntent> failedPreparationCancellationIntent;
  uint64_t outputProgressRevision{1};
  unsigned int finalOwnerWaitCalls{};
  std::vector<std::string> retiredCapabilityIds;
  std::optional<KODI::VIDEO::OutputEnvironmentIdentity>
      environmentChangeDuringHostActivation;
  unsigned int baseRenderCalls{};
  uint64_t hostTicketGeneration{};
  VulkanRuntimeBundle* staged{};

  std::optional<VulkanNativeRuntimeSnapshot> AcquireSnapshot() noexcept override
  {
    calls.emplace_back("snapshot");
    return current;
  }

  void SetDrawableSnapshot(uint64_t generation)
  {
    const auto environmentIdentity = current ? current->outputEnvironmentIdentity
                                             : KODI::VIDEO::OutputEnvironmentIdentity{};
    current = Snapshot(generation);
    current->outputEnvironmentIdentity = environmentIdentity;
  }

  bool NativeDisplayMutationInProgress() const noexcept override
  {
    return nativeDisplayMutationInProgress;
  }

  bool HasPendingOutputTransition() const noexcept override
  {
    return outputTransitionPending;
  }

  bool CanPrepareSuccessorWhileActive(const VulkanRuntimeBundle& active,
                                      const VulkanNativeRuntimeRecipe&,
                                      const VulkanNativeRuntimeSnapshot& snapshot) noexcept override
  {
    if (!allowActiveSuccessorPreparation || outputTransitionPending || !active.IsActive())
      return false;
    const auto key = MakeVulkanRuntimeRealizationKey(
        snapshot,
        active.Foundation() ? active.Foundation()->Device().ExecutionContext().physicalDevice
                           : KODI::RENDERING::GraphicsPhysicalDeviceIdentity::UNKNOWN);
    return key && active.RealizationKey() && *key == *active.RealizationKey();
  }

  OutputActivationProgressIdentity OutputActivationProgressState() const noexcept override
  {
    return {outputProgressRevision, static_cast<uint64_t>(outputTransitionPending)};
  }

  VulkanNativeRuntimeBuilderResult BuildCandidate(const VulkanNativeRuntimeRecipe& recipe,
                                                   const VulkanNativeRuntimeSnapshot& snapshot,
                                                   VulkanRuntimeBundle*)
      noexcept override
  {
    calls.emplace_back("build");
    builds.push_back(snapshot.drawableGeneration.value);
    builtRecipes.push_back(recipe);
    if (shutdownDuringNextBuild && controller)
    {
      shutdownDuringNextBuild = false;
      controller->RequestShutdown();
    }
    if (changeGenerationDuringNextBuild)
    {
      current = Snapshot(changeGenerationDuringNextBuild);
      current->outputEnvironmentIdentity = recipe.outputEnvironment.Identity();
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
    if (recipe.outputEnvironment.Identity().IsValid() &&
        !candidate->SetOutputEnvironment(recipe.outputEnvironment))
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

  bool CancelFailedVideoOutputPreparation(
      const VulkanVideoOutputPreparationIntent& intent) noexcept override
  {
    ++failedPreparationCancellationCalls;
    failedPreparationCancellationIntent = intent;
    return failedPreparationCancellationReady;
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
    if (environmentChangeDuringHostActivation && current)
    {
      current->outputEnvironmentIdentity = *environmentChangeDuringHostActivation;
      environmentChangeDuringHostActivation.reset();
    }
    return HostActivationTicket{++hostTicketGeneration, &runtime, std::nullopt};
  }

  void CommitHostActivation(HostActivationTicket ticket) noexcept override
  {
    calls.emplace_back("host_commit");
    if (shutdownDuringNextHostCommit && controller)
    {
      shutdownDuringNextHostCommit = false;
      controller->RequestShutdown();
    }
    activeWasVisibleDuringActivate = controller && controller->CurrentExecutionRuntime() == ticket.candidate;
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
    activeWasVisibleDuringActivate = controller && controller->CurrentExecutionRuntime() == &runtime;
    return !failActivate && runtime.Activate();
  }

  void RuntimePublished(VulkanRuntimeBundle& runtime) noexcept override
  {
    candidatePublicationEvents.emplace_back("published");
    publishedCandidateWasActive = controller && controller->IsActive() &&
                                  controller->CurrentExecutionRuntime() == &runtime;
  }

  void RuntimeExecutionWithdrawn(
      const VulkanRuntimeExecutionAuthority::RecordHandle& record) noexcept override
  {
    ++runtimeExecutionWithdrawnCalls;
    withdrawnExecutionRecord = record;
  }

  bool Retire(VulkanRuntimeBundle& runtime) noexcept override
  {
    calls.emplace_back("retire");
    if (!runtime.BeginRetire() || !runtime.FinishRetire())
      return false;
    retired.push_back(&runtime);
    retiredCapabilityIds.emplace_back(runtime.Capabilities().vendor);
    return true;
  }

  bool RetiredRuntimeResourcesTerminal(const VulkanRuntimeBundle&) const noexcept override
  {
    return !holdRetiredResources;
  }

  VulkanRuntimeRetiredResourcesProgress ProgressRetiredRuntimeResourcesWithStatus(
      VulkanRuntimeBundle& runtime) noexcept override
  {
    calls.emplace_back("retired_resources_progress");
    retiredResourceProgressOwners.push_back(&runtime);
    if (&runtime == failRetiredResourcesFor)
      return VulkanRuntimeRetiredResourcesProgress::FAILED;
    return holdRetiredResources ? VulkanRuntimeRetiredResourcesProgress::PENDING
                                : VulkanRuntimeRetiredResourcesProgress::COMPLETE;
  }

  VulkanRuntimeShutdownWaitStatus WaitForFinalShutdownOwnerTasks() noexcept override
  {
    ++finalOwnerWaitCalls;
    calls.emplace_back("final_owner_wait");
    if (ownerTaskCompletesBeforeWait)
    {
      ownerTaskCompletesBeforeWait = false;
      ownerTaskPending = false;
      holdRetiredResources = false;
      return VulkanRuntimeShutdownWaitStatus::NO_PENDING_TASKS;
    }
    if (ownerTaskPending)
    {
      ownerTaskPending = false;
      holdRetiredResources = false;
      return VulkanRuntimeShutdownWaitStatus::COMPLETE;
    }
    return VulkanRuntimeShutdownWaitStatus::NO_PENDING_TASKS;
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
    auto recipe = TEST::GuiOnlyRecipe();
    host.current->outputEnvironmentIdentity = recipe.outputEnvironment.Identity();
    ASSERT_TRUE(controller.SetRecipe(recipe));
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
  using DescriptionFactory =
      KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPreparationFactory;

  enum class TestOutputOwnerLifecycle
  {
    PREPARED,
    PUBLISHED,
    RETIRING,
    TERMINAL,
    CANCELLED,
  };

  struct TestOutputOwnerBinding
  {
    VulkanRuntimeBundle* runtime{};
    KODI::VIDEO::OutputTransitionCorrelation correlation;
    KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner;
    uint64_t runtimeGeneration{};
    KODI::VIDEO::OutputActiveOwnerIdentity activeOwner;
    TestOutputOwnerLifecycle lifecycle{TestOutputOwnerLifecycle::PREPARED};
    bool holdRetirementCompletion{};
    bool retirementCompletionDelivered{};
  };

  NativeGraphRuntimeHost()
    : descriptionOwnerExecutor(
          std::make_shared<StagedPqDescriptionOwnerExecutor>()),
      descriptionFactory(std::make_unique<DescriptionFactory>(descriptionBackend,
                                                               descriptionOwnerExecutor))
  {
  }

  ~NativeGraphRuntimeHost() override
  {
    if (g_videoPreparationTestApiState == &videoPreparationApiState)
      g_videoPreparationTestApiState = nullptr;
  }

  VulkanNativeRuntimeRecipe recipe{TEST::GuiOnlyRecipe()};
  uint64_t drawableGeneration{1};
  std::shared_ptr<StagedPqDescriptionOwnerExecutor> descriptionOwnerExecutor;
  StagedPqDescriptionBackend descriptionBackend;
  std::unique_ptr<DescriptionFactory> descriptionFactory;
  bool prepareCandidateImageDescriptionForNextBuild{};
  std::weak_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>
      lastCandidateImageDescriptionOwner;
  std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandImageDescriptionPhysicalCompletionRecord>
      lastCandidateImageDescriptionCompletion;
  bool enableSwapchainMaintenance1ForBuild{};
  bool preservePredecessorPresentFenceStatusForTest{};
  std::vector<std::unique_ptr<TEST::NativeGraphState>> states;
  struct RuntimeNativeGraphState
  {
    VulkanRuntimeBundle* runtime{};
    TEST::NativeGraphState* state{};
  };
  std::vector<RuntimeNativeGraphState> runtimeNativeGraphStates;
  // Keep the currently activated fake runtime's callback state alive and bound until the
  // controller has finished using that runtime. Candidate construction uses a nested binding;
  // PrepareHostActivation switches this binding only after the exact candidate is known.
  std::optional<TEST::ScopedNativeGraphStateBinding> activeNativeGraphStateBinding;
  VideoPreparationTestApiState videoPreparationApiState;
  std::vector<VulkanRuntimeBundle*> attached;
  std::vector<VulkanRuntimeBundle*> retired;
  std::vector<VulkanRuntimeBundle*> detached;
  std::vector<uint64_t> builtDrawableGenerations;
  std::vector<KODI::VIDEO::OutputEnvironmentIdentity> builtEnvironmentIdentities;
  std::vector<std::optional<KODI::VIDEO::OutputTransitionCorrelation>>
      builtTransitionCorrelations;
  std::vector<std::optional<KODI::VIDEO::OutputTransitionCorrelation>>
      outputActivationCorrelations;
  std::vector<bool> retiredAfterQuiescence;
  struct TerminalAuthorityEntry
  {
    std::shared_ptr<VulkanRuntimeFoundation> foundation;
    std::optional<VulkanTerminalDeviceTeardownAuthority> authority;
  };
  std::vector<TerminalAuthorityEntry> terminalAuthorities;
  unsigned int terminalAuthorityAttempts{};
  std::vector<std::vector<uint64_t>> terminalAuthoritySnapshots;
  unsigned int terminalRuntimeFinalizations{};
  bool retiredAfterTerminalAuthority{};
  bool retiredWithNormalQuiescence{};
  KODI::VIDEO::PresentationTargetAuthority* presentationAuthority{};
  VulkanRuntimeBundle* activePresentationOwner{};
  uint64_t activePresentationOwnerGeneration{};
  KODI::VIDEO::PresentationTargetIdentity activePresentationOwnerIdentity;
  unsigned int retiredResourceProgressCalls{};
  std::vector<TestOutputOwnerBinding> outputOwnerBindings;
  bool holdNextOutputOwnerRetirement{};
  bool outputOwnerPublicationContractValid{true};
  std::string outputOwnerPublicationFailureReason;
  VulkanRuntimeGenerationController* controller{};
  unsigned int baseRenderCalls{};
  uint64_t hostTicketGeneration{};
  uint64_t outputActivationTicketGeneration{};
  uint64_t outputActiveOwnerGeneration{1};
  std::optional<VulkanRuntimeGenerationController::ActivationTransactionPhase>
      phaseObservedAfterRuntimeBeforeOutputCommit;
  VulkanRuntimeBundle* staged{};
  VulkanRuntimeBundle* preparedCandidate{};
  VulkanRuntimeBundle* lastBuiltCandidate{};
  bool returnBusyOnce{};
  bool busyReturned{};
  bool returnStaleAfterBusy{};
  bool staleReturned{};
  bool failNextSwapchainCreate{};
  bool shutdownDuringNextSwapchainCreate{};
  bool shutdownRequestedFromSwapchainCreate{};
  CandidatePublicationReadiness candidatePublicationReadiness{
      CandidatePublicationReadiness::READY};
  VulkanRuntimeBundle* publicationCandidate{};
  std::vector<VulkanRuntimeBundle*> candidatePublicationCancelled;
  unsigned int outputActivationCalls{};
  unsigned int candidatePublicationPrepareCalls{};
  unsigned int candidatePublicationCancelCalls{};
  unsigned int hostActivationPrepareCalls{};
  unsigned int hostActivationCommits{};
  unsigned int hostActivationCancels{};
  unsigned int runtimePublishedCalls{};
  unsigned int outputActivationCommittedCalls{};
  unsigned int outputActivationCancellationCalls{};
  unsigned int outputDeferralFinishCalls{};
  uint64_t revokedCandidateVideoWorkOwner{};
  bool HasRevokedCandidateVideoWorkAuthority(
      const VulkanRuntimeBundle& candidate) noexcept override
  {
    return revokedCandidateVideoWorkOwner != 0 &&
           candidate.OwnerInstanceIdentity().value == revokedCandidateVideoWorkOwner;
  }

  unsigned int outputPlanPreflightCalls{};
  bool outputPlanPreflightReady{true};
  uint64_t outputPlanPreflightRevision{1};
  bool allowActiveCandidatePreparation{};
  bool failPqTargetPreparation{};
  std::optional<VulkanRuntimePresentationEligibility> presentationEligibilityOverride;
  unsigned int activeCandidatePreparationChecks{};
  VulkanNativeRuntimeBuilderStatus lastBuilderStatus{
      VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS};
  VulkanRuntimeOutputRealizationResult lastOutputRealization;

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
    builtEnvironmentIdentities.push_back(candidateRecipe.outputEnvironment.Identity());
    builtTransitionCorrelations.push_back(candidateRecipe.outputTransitionCorrelation);
    states.emplace_back(std::make_unique<TEST::NativeGraphState>());
    auto& candidateState = *states.back();
    if (preservePredecessorPresentFenceStatusForTest)
    {
      // The mock Vulkan entry points are process-global and the controller can advance more
      // than one runtime during a single pass. Carry exact fence answers into the callback
      // context that may be active while a retained predecessor is observed.
      for (std::size_t prior = 0; prior + 1 < states.size(); ++prior)
      {
        candidateState.presentFences.insert(candidateState.presentFences.end(),
                                            states[prior]->presentFences.begin(),
                                            states[prior]->presentFences.end());
        for (const auto& [fence, status] : states[prior]->presentFenceStatusByFence)
          candidateState.presentFenceStatusByFence.emplace_back(fence, status);
      }
    }
    // Enable present-release fences only for tests that explicitly request the
    // exact WSI release contract before the device is constructed.
    candidateState.enableSwapchainMaintenance1 =
        enableSwapchainMaintenance1ForBuild;
    if (failNextSwapchainCreate)
    {
      candidateState.swapchainCreateResult = VK_ERROR_INITIALIZATION_FAILED;
      failNextSwapchainCreate = false;
    }
    if (shutdownDuringNextSwapchainCreate)
    {
      candidateState.beforeSwapchainCreateContext = this;
      candidateState.beforeSwapchainCreate = [](void* context) noexcept {
        auto& host = *static_cast<NativeGraphRuntimeHost*>(context);
        host.shutdownDuringNextSwapchainCreate = false;
        host.shutdownRequestedFromSwapchainCreate = true;
        if (host.controller)
          host.controller->RequestShutdown();
      };
    }
    if (candidateRecipe.outputPolicy.encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ)
    {
      auto buildRecipe = candidateRecipe;
      if (!buildRecipe.videoOutputPreparationIntent)
      {
        // This controller-only fake host has no live PresentationTargetAuthority. Give
        // GUI-only/legacy test candidates a concrete, test-local PQ target identity; production
        // Wayland construction always supplies the identity from PTA in BuildOutputRealizationInput.
        const auto target = MakeTestPqPresentationIdentity(
            snapshot, candidateRecipe.outputEnvironment.range.value_or(
                          KODI::VIDEO::OutputColorRange::FULL));
        if (!target)
          return {VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED, {}, {}, {}};
        buildRecipe.videoOutputPreparationIntent.reset();
      }
      if (buildRecipe.videoOutputPreparationIntent)
        g_videoPreparationTestApiState = &videoPreparationApiState;
      if (failPqTargetPreparation)
        buildRecipe.outputImageApi.createImage = FailOutputImageCreate;
      auto& state = *states.back();
      TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
      state.surfaceExtent = snapshot.guiExtent;
      state.draw.maxImageExtent = {snapshot.guiExtent.width, snapshot.guiExtent.height, 1};
      auto nativeApis = TEST::NativeApis();
      nativeApis.surfaceFacts.getFormats = PackedTenBitPqSurfaceFormatsWithCapacityCheck;
      const auto resolveOutput = [this, &buildRecipe](VulkanRuntimeBundle& candidate,
                                                      const VulkanNativeRuntimeSnapshot& fresh)
          -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
        auto output = TEST::PqInternalOutputResolver()(candidate, fresh);
        if (!output || !candidate.OutputPolicy() || !fresh.geometry.drawableGeneration)
          return std::nullopt;
        if (buildRecipe.videoOutputPreparationIntent)
        {
          if (!buildRecipe.videoOutputPreparationIntent->IsValid())
            return std::nullopt;
          output->presentationGeneration =
              buildRecipe.videoOutputPreparationIntent->presentationTargetGeneration.value;
          output->presentationTargetIdentity =
              buildRecipe.videoOutputPreparationIntent->presentationTargetIdentity;
        }
        else
        {
          const auto target = MakeTestPqPresentationIdentity(
              fresh, buildRecipe.outputEnvironment.range.value_or(
                         KODI::VIDEO::OutputColorRange::FULL));
          if (!target)
            return std::nullopt;
          output->presentationGeneration = fresh.drawableGeneration.value;
          output->presentationTargetIdentity = *target;
        }

        const auto& policy = *candidate.OutputPolicy();
        const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity identity{
            candidate.OwnerInstanceIdentity(), candidate.Generation(),
            {policy.authorityIdentity, policy.generation}, 81, 82, 83, 84,
            fresh.surfaceIdentity, *fresh.geometry.drawableGeneration};
        KODI::VIDEO::OutputImageDescriptionContract parameters;
        parameters.encoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
        parameters.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
        parameters.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
        parameters.range = KODI::VIDEO::OutputColorRange::FULL;
        auto description = KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner::Prepare(
            identity, parameters, *descriptionFactory);
        if (!description)
          return std::nullopt;
        output->candidateImageDescription = std::move(description);
        return output;
      };
      auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
          buildRecipe, snapshot, resolveOutput, nativeApis, predecessor);
      if (result.Succeeded() && result.bundle && result.bundle->CandidateImageDescription())
        static_cast<void>(MakeLatestStagedPqDescriptionReady(descriptionBackend));
      lastBuilderStatus = result.status;
      lastOutputRealization = result.outputRealization;
      lastBuiltCandidate = result.bundle.get();
      if (result.Succeeded() && result.bundle)
        runtimeNativeGraphStates.push_back({result.bundle.get(), &candidateState});
      return result;
    }
    auto result = TEST::BuildGuiOnlyRuntime(*states.back(), snapshot.drawableGeneration.value,
                                            candidateRecipe, {64, 36}, predecessor);
    if (prepareCandidateImageDescriptionForNextBuild && result.Succeeded() && result.bundle)
    {
      prepareCandidateImageDescriptionForNextBuild = false;
      const auto& policy = result.bundle->OutputPolicy();
      const auto& realization = result.bundle->RealizationKey();
      if (!policy || !realization)
        return {VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED, {}, {}, {}};
      const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionIdentity identity{
          result.bundle->OwnerInstanceIdentity(), result.bundle->Generation(),
          {policy->authorityIdentity, policy->generation}, 81, 82, 83, 84,
          realization->surface, realization->drawable};
      KODI::VIDEO::OutputImageDescriptionContract parameters;
      parameters.encoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
      parameters.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
      parameters.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
      parameters.range = KODI::VIDEO::OutputColorRange::FULL;
      auto owner = KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner::Prepare(
          identity, parameters, *descriptionFactory);
      if (!owner)
        return {VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED, {}, {}, {}};
      lastCandidateImageDescriptionCompletion = owner->GetPhysicalCompletionRecord();
      lastCandidateImageDescriptionOwner = owner;
      // The preparation factory's ArmCallbacks task is owner-thread work too. Complete it before
      // simulating the asynchronous READY event.
      descriptionOwnerExecutor->DrainOne();
      const auto ready = MakeLatestStagedPqDescriptionReady(descriptionBackend);
      if (ready != KODI::WINDOWING::WAYLAND::WaylandImageDescriptionCallbackResult::ACCEPTED)
        return {VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED, {}, {}, {}};
      // Reject the next enqueue specifically at the later retirement request, not during owner
      // preparation.
      descriptionOwnerExecutor->nextEnqueueResult =
          KODI::WINDOWING::WAYLAND::WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE;
      if (!KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
              AttachCandidateImageDescription(*result.bundle, std::move(owner)))
        return {VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED, {}, {}, {}};
    }
    lastBuilderStatus = result.status;
    lastOutputRealization = result.outputRealization;
    lastBuiltCandidate = result.bundle.get();
    if (result.Succeeded() && result.bundle)
      runtimeNativeGraphStates.push_back({result.bundle.get(), states.back().get()});
    return result;
  }

  TEST::NativeGraphState* NativeGraphStateFor(const VulkanRuntimeBundle& runtime) const noexcept
  {
    const auto found = std::find_if(
        runtimeNativeGraphStates.begin(), runtimeNativeGraphStates.end(),
        [&runtime](const RuntimeNativeGraphState& entry) { return entry.runtime == &runtime; });
    return found == runtimeNativeGraphStates.end() ? nullptr : found->state;
  }

  bool BindNativeGraphStateFor(const VulkanRuntimeBundle& runtime) noexcept
  {
    auto* const state = NativeGraphStateFor(runtime);
    if (!state)
      return false;
    activeNativeGraphStateBinding.emplace(*state);
    return TEST::g_nativeGraphState == state && TEST::g_state == &state->draw;
  }

  bool IsNativeGraphStateBoundTo(const VulkanRuntimeBundle& runtime) const noexcept
  {
    const auto* const state = NativeGraphStateFor(runtime);
    return state && TEST::g_nativeGraphState == state && TEST::g_state == &state->draw;
  }

  bool CanPrepareSuccessorWhileActive(
      const VulkanRuntimeBundle& active,
      const VulkanNativeRuntimeRecipe& desired,
      const VulkanNativeRuntimeSnapshot& snapshot) noexcept override
  {
    ++activeCandidatePreparationChecks;
    const bool executionOnlyPqPreparation = desired.videoOutputPreparationIntent &&
                                            desired.videoRequest &&
                                            desired.outputPolicy.encoding ==
                                                KODI::VIDEO::OutputSurfaceEncoding::PQ;
    const bool guiOnlyPqOutputRequest =
        desired.runtimeOutputRequest &&
        desired.runtimeOutputRequest->domain == KODI::WINDOWING::RuntimeOutputDomain::HDR &&
        desired.runtimeOutputRequest->participants ==
            KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY &&
        desired.outputPolicy.encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ;
    if (!allowActiveCandidatePreparation || !active.IsActive() ||
        (desired.videoRequest && !executionOnlyPqPreparation) ||
        (desired.runtimeOutputRequest && !guiOnlyPqOutputRequest) ||
        desired.outputTransitionCorrelation || active.VideoGraph() ||
        active.OutputTransitionProvenance())
      return false;
    const auto key = MakeVulkanRuntimeRealizationKey(
        snapshot, active.Foundation() ? active.Foundation()->Device().ExecutionContext().physicalDevice
                                      : KODI::RENDERING::GraphicsPhysicalDeviceIdentity::UNKNOWN);
    return key && active.RealizationKey() && *key == *active.RealizationKey() &&
           (!desired.foundation.expectedIdentity ||
            *desired.foundation.expectedIdentity == key->physicalDevice);
  }

  VulkanRuntimePresentationEligibility PresentationEligibility(
      const VulkanRuntimeBundle& candidate) const noexcept override
  {
    return presentationEligibilityOverride.value_or(candidate.PresentationEligibility());
  }

  CandidatePublicationReadiness PrepareCandidatePublication(
      VulkanRuntimeBundle& candidate) noexcept override
  {
    ++candidatePublicationPrepareCalls;
    publicationCandidate = &candidate;
    auto* const nativeState = NativeGraphStateFor(candidate);
    if (!nativeState)
      return CandidatePublicationReadiness::FAILED;
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*nativeState};
    if (candidatePublicationReadiness != CandidatePublicationReadiness::READY)
      return candidatePublicationReadiness;

    const auto correlation = candidate.OutputTransitionProvenance();
    if (!correlation)
      return candidatePublicationReadiness;
    if (!RegisterOutputOwnerBinding(candidate, *correlation))
      return CandidatePublicationReadiness::FAILED;
    return candidatePublicationReadiness;
  }

  void CancelCandidatePublication(VulkanRuntimeBundle& candidate) noexcept override
  {
    ++candidatePublicationCancelCalls;
    candidatePublicationCancelled.emplace_back(&candidate);
    auto* const nativeState = NativeGraphStateFor(candidate);
    if (!nativeState)
      return;
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*nativeState};
    auto* binding = FindOutputOwnerBinding(candidate);
    // PrepareCandidatePublication may have deferred before registering a binding. If that
    // exact correlated candidate is then cancelled, record the cancellation against its
    // production-issued provenance so retirement can distinguish "never published" from
    // an unaccounted-for owner obligation.
    if (!binding)
    {
      const auto correlation = candidate.OutputTransitionProvenance();
      if (correlation && RegisterOutputOwnerBinding(candidate, *correlation))
        binding = FindOutputOwnerBinding(candidate);
    }
    if (binding && binding->lifecycle == TestOutputOwnerLifecycle::PREPARED)
      binding->lifecycle = TestOutputOwnerLifecycle::CANCELLED;
  }

  std::optional<HostActivationTicket> PrepareHostActivation(
      VulkanRuntimeBundle& runtime) noexcept override
  {
    ++hostActivationPrepareCalls;
    if (staged)
      return std::nullopt;
    auto* const nativeState = NativeGraphStateFor(runtime);
    if (!nativeState)
      return std::nullopt;
    {
      TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*nativeState};
      if (!runtime.PrepareActivation())
        return std::nullopt;
    }
    if (!BindNativeGraphStateFor(runtime))
      return std::nullopt;
    staged = &runtime;
    preparedCandidate = &runtime;
    return HostActivationTicket{++hostTicketGeneration, &runtime, std::nullopt};
  }

  void CommitHostActivation(HostActivationTicket ticket) noexcept override
  {
    if (!ticket.IsValid() || staged != ticket.candidate ||
        !BindNativeGraphStateFor(*staged))
      return;
    staged->CommitPreparedActivation();
    ++hostActivationCommits;
    attached.push_back(staged);
    staged = nullptr;
  }

  void CancelHostActivation(HostActivationTicket ticket) noexcept override
  {
    ++hostActivationCancels;
    if (staged && ticket.candidate == staged)
    {
      if (auto* const nativeState = NativeGraphStateFor(*staged))
      {
        TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*nativeState};
        staged->CancelPreparedActivation();
      }
    }
    staged = nullptr;
    auto* const current = controller ? controller->CurrentExecutionRuntime() : nullptr;
    if (current)
      static_cast<void>(BindNativeGraphStateFor(*current));
    else
      activeNativeGraphStateBinding.reset();
  }

  void CancelOutputActivationTransaction(
      const OutputActivationPreparationTicket&,
      const KODI::VIDEO::OutputActivationTransaction&) noexcept override
  {
    ++outputActivationCancellationCalls;
  }

  void FinishOutputActivationCancellation(
      const OutputActivationPreparationTicket&) noexcept override
  {
    ++outputDeferralFinishCalls;
  }

  void RuntimePublished(VulkanRuntimeBundle&) noexcept override { ++runtimePublishedCalls; }

  bool RetiredRuntimeResourcesTerminal(const VulkanRuntimeBundle& runtime) const noexcept override
  {
    if (!runtime.IsCandidateImageDescriptionRetirementTerminal())
      return false;
    const auto correlation = runtime.OutputTransitionProvenance();
    if (!correlation)
      return true;
    const auto binding = FindOutputOwnerBinding(runtime);
    return binding && (binding->lifecycle == TestOutputOwnerLifecycle::TERMINAL ||
                       binding->lifecycle == TestOutputOwnerLifecycle::CANCELLED);
  }

  bool RuntimeRequiredByPresentationAuthority(
      const VulkanRuntimeBundle& runtime) noexcept override
  {
    if (!presentationAuthority || !controller)
      return false;
    const auto presentation = presentationAuthority->Snapshot();
    const auto requiredBy = [&](const auto& target)
    {
      return target && controller->FindCommittedRuntimeForPresentationTarget(
                           target->generation, target->identity) == &runtime;
    };
    return requiredBy(presentation.active) || requiredBy(presentation.retiring);
  }

  VulkanRuntimeBundle* ResolveExactActivePresentationOwner() const noexcept
  {
    if (!presentationAuthority || !activePresentationOwner)
      return nullptr;
    const auto presentation = presentationAuthority->Snapshot();
    return presentation.active &&
                   presentation.active->generation.value == activePresentationOwnerGeneration &&
                   presentation.active->identity == activePresentationOwnerIdentity
               ? activePresentationOwner
               : nullptr;
  }

  KODI::VIDEO::PresentationTargetCoordinatorSnapshot ObservePresentationTargets() const override
  {
    return presentationAuthority ? presentationAuthority->Snapshot()
                                 : KODI::VIDEO::PresentationTargetCoordinatorSnapshot{};
  }

  bool ProgressRetiredRuntimeResources(VulkanRuntimeBundle& runtime) noexcept override
  {
    return ProgressRetiredRuntimeResourcesWithStatus(runtime) ==
           VulkanRuntimeRetiredResourcesProgress::COMPLETE;
  }

  VulkanRuntimeRetiredResourcesProgress ProgressRetiredRuntimeResourcesWithStatus(
      VulkanRuntimeBundle& runtime) noexcept override
  {
    using Progress = VulkanRuntimeRetiredResourcesProgress;
    ++retiredResourceProgressCalls;
    auto* const nativeState = NativeGraphStateFor(runtime);
    if (!nativeState)
      return Progress::FAILED;
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*nativeState};
    // Exact terminal device authority permits final-shutdown teardown without fabricating
    // the ordinary local command/lease quiescence certificate. Match the production Wayland
    // host: only a genuinely live, nonterminal runtime must first become locally quiescent.
    if (!runtime.IsLocallyQuiescent() && !runtime.IsFinalShutdownTerminal())
      return Progress::PENDING;
    const auto candidateStatus = runtime.ProgressCandidateImageDescriptionRetirement();
    if (candidateStatus ==
        VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_UNAVAILABLE)
      return Progress::OWNER_UNAVAILABLE;
    if (candidateStatus ==
        VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_ADMISSION_CLOSED)
      return Progress::OWNER_ADMISSION_CLOSED;
    if (candidateStatus ==
            VulkanRuntimeCandidateImageDescriptionRetirementStatus::IDENTITY_MISMATCH ||
        candidateStatus ==
            VulkanRuntimeCandidateImageDescriptionRetirementStatus::RETIREMENT_FAILED)
      return Progress::FAILED;
    const bool candidateTerminal =
        candidateStatus == VulkanRuntimeCandidateImageDescriptionRetirementStatus::NOT_REQUIRED ||
        candidateStatus == VulkanRuntimeCandidateImageDescriptionRetirementStatus::COMPLETE;
    if (!candidateTerminal)
      return Progress::PENDING;

    const auto correlation = runtime.OutputTransitionProvenance();
    if (!correlation)
      return Progress::COMPLETE;
    auto* binding = FindOutputOwnerBinding(runtime);
    if (!binding)
      return runtime.HasOutputOwnerBindingsPublished() ? Progress::FAILED : Progress::COMPLETE;
    if (binding->lifecycle == TestOutputOwnerLifecycle::CANCELLED ||
        binding->lifecycle == TestOutputOwnerLifecycle::TERMINAL)
      return Progress::COMPLETE;
    if (binding->correlation != *correlation ||
        binding->runtimeOwner != runtime.OwnerInstanceIdentity() ||
        binding->runtimeGeneration != runtime.Generation())
      return Progress::FAILED;

    if (binding->lifecycle == TestOutputOwnerLifecycle::PUBLISHED)
    {
      binding->lifecycle = TestOutputOwnerLifecycle::RETIRING;
      binding->holdRetirementCompletion = holdNextOutputOwnerRetirement;
      holdNextOutputOwnerRetirement = false;
      // There is no independent Wayland/WSI owner in this fake. With no injected pending
      // owner completion, this same owner opportunity completes the local retirement after
      // the exact GPU/resource and image-description prerequisites above are terminal.
      if (!binding->holdRetirementCompletion)
      {
        binding->lifecycle = TestOutputOwnerLifecycle::TERMINAL;
        return Progress::COMPLETE;
      }
      return Progress::PENDING;
    }
    if (binding->lifecycle != TestOutputOwnerLifecycle::RETIRING)
      return Progress::PENDING;

    // This fake owner has no independent Wayland/WSI object. Its binding represents the
    // correlated runtime publication and can complete only after the exact runtime's local
    // GPU/resource drain and image-description cleanup above have completed. A held binding
    // requires its own owner completion event; GPU or presentation completion is never inferred.
    if (binding->holdRetirementCompletion && !binding->retirementCompletionDelivered)
      return Progress::PENDING;
    binding->lifecycle = TestOutputOwnerLifecycle::TERMINAL;
    return Progress::COMPLETE;
  }

  bool AuthorizeFinalShutdownRuntime(VulkanRuntimeBundle& runtime) noexcept override
  {
    ++terminalAuthorityAttempts;
    terminalAuthoritySnapshots.emplace_back(runtime.ShutdownProgressSnapshot());
    const auto& foundation = runtime.FoundationDomain();
    if (!foundation)
      return false;
    const auto found = std::find_if(
        terminalAuthorities.begin(), terminalAuthorities.end(),
        [&foundation](const auto& entry) { return entry.foundation == foundation; });
    if (found != terminalAuthorities.end())
      return found->authority && found->authority->IsValid();
    auto attempt = foundation->Device().EstablishTerminalTeardownAuthority();
    if (attempt.status != VulkanDeviceTerminalTeardownStatus::AUTHORIZED ||
        !attempt.authority)
      return false;
    terminalAuthorities.push_back({foundation, std::move(attempt.authority)});
    return true;
  }

  bool HasFinalShutdownAuthority(const VulkanRuntimeBundle& runtime) const noexcept override
  {
    const auto& foundation = runtime.FoundationDomain();
    const auto found = std::find_if(
        terminalAuthorities.begin(), terminalAuthorities.end(),
        [&foundation](const auto& entry) { return entry.foundation == foundation; });
    return found != terminalAuthorities.end() && found->authority &&
           found->authority->IsValid();
  }

  bool FinalizeRuntimeForFinalShutdown(VulkanRuntimeBundle& runtime) noexcept override
  {
    const auto& foundation = runtime.FoundationDomain();
    const auto found = std::find_if(
        terminalAuthorities.begin(), terminalAuthorities.end(),
        [&foundation](const auto& entry) { return entry.foundation == foundation; });
    if (found == terminalAuthorities.end() || !found->authority ||
        !runtime.FinalizeForTerminalShutdown(*found->authority))
      return false;
    ++terminalRuntimeFinalizations;
    return true;
  }

  bool ConsumeTerminalAuthorities() noexcept
  {
    for (auto& entry : terminalAuthorities)
    {
      if (!entry.foundation || !entry.authority ||
          !entry.foundation->ConsumeTerminalTeardownAuthority(*entry.authority))
        return false;
      entry.authority.reset();
    }
    terminalAuthorities.clear();
    return true;
  }

  void OutputActivationCommitted(
      VulkanRuntimeBundle*,
      VulkanRuntimeBundle& candidate,
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      const VulkanRuntimeGenerationHost::HostActivationTicket& hostTicket) noexcept override
  {
    ++outputActivationCommittedCalls;
    if (!candidate.OutputTransitionProvenance() && !reservation.IsValid())
      return; // Initial activation has no correlated output-owner publication.
    auto* binding = FindOutputOwnerBinding(candidate);
    if (!binding)
      outputOwnerPublicationFailureReason = "NO_PREPARED_BINDING";
    else if (!reservation.IsValid())
      outputOwnerPublicationFailureReason = "INVALID_RESERVATION";
    else if (reservation.correlation != binding->correlation)
      outputOwnerPublicationFailureReason = "RESERVATION_CORRELATION_MISMATCH";
    else if (!hostTicket.IsValid() || hostTicket.candidate != &candidate)
      outputOwnerPublicationFailureReason = "HOST_TICKET_MISMATCH";
    else if (binding->runtimeOwner != candidate.OwnerInstanceIdentity())
      outputOwnerPublicationFailureReason = "RUNTIME_OWNER_MISMATCH";
    else if (binding->runtimeGeneration != candidate.Generation())
      outputOwnerPublicationFailureReason = "RUNTIME_GENERATION_MISMATCH";
    if (!outputOwnerPublicationFailureReason.empty())
    {
      outputOwnerPublicationContractValid = false;
      return;
    }
    binding->activeOwner = reservation.coordinator.successorOwnerIdentity;
    binding->lifecycle = TestOutputOwnerLifecycle::PUBLISHED;
  }

  bool CompleteExactOutputOwnerRetirement(VulkanRuntimeBundle& runtime) noexcept
  {
    auto* binding = FindOutputOwnerBinding(runtime);
    if (!binding || binding->lifecycle != TestOutputOwnerLifecycle::RETIRING ||
        !binding->holdRetirementCompletion || !runtime.IsLocallyQuiescent() ||
        !runtime.IsCandidateImageDescriptionRetirementTerminal() ||
        binding->runtimeOwner != runtime.OwnerInstanceIdentity() ||
        binding->runtimeGeneration != runtime.Generation() ||
        binding->correlation != runtime.OutputTransitionProvenance())
      return false;
    binding->retirementCompletionDelivered = true;
    return true;
  }

  const TestOutputOwnerBinding* FindOutputOwnerBinding(
      const VulkanRuntimeBundle& runtime) const noexcept
  {
    const auto correlation = runtime.OutputTransitionProvenance();
    if (!correlation)
      return nullptr;
    return FindOutputOwnerBinding(runtime.OwnerInstanceIdentity(), runtime.Generation(),
                                  *correlation);
  }

  const TestOutputOwnerBinding* FindOutputOwnerBinding(
      KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner,
      uint64_t runtimeGeneration,
      KODI::VIDEO::OutputTransitionCorrelation correlation) const noexcept
  {
    const auto found = std::find_if(outputOwnerBindings.begin(), outputOwnerBindings.end(),
                                    [runtimeOwner, runtimeGeneration, correlation](const auto& binding)
    {
      return binding.correlation == correlation && binding.runtimeOwner == runtimeOwner &&
             binding.runtimeGeneration == runtimeGeneration;
    });
    return found == outputOwnerBindings.end() ? nullptr : &*found;
  }

  TestOutputOwnerBinding* FindOutputOwnerBinding(VulkanRuntimeBundle& runtime) noexcept
  {
    return const_cast<TestOutputOwnerBinding*>(
        std::as_const(*this).FindOutputOwnerBinding(runtime));
  }

  bool RegisterOutputOwnerBinding(
      VulkanRuntimeBundle& runtime,
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
  {
    const auto owner = runtime.OwnerInstanceIdentity();
    const uint64_t generation = runtime.Generation();
    if (!correlation.IsValid() || !owner.IsValid() || generation == 0)
      return false;
    const auto existing = std::find_if(outputOwnerBindings.begin(), outputOwnerBindings.end(),
                                       [&runtime](const auto& binding)
    {
      return binding.runtime == &runtime && binding.correlation == runtime.OutputTransitionProvenance() &&
             binding.runtimeOwner == runtime.OwnerInstanceIdentity() &&
             binding.runtimeGeneration == runtime.Generation();
    });
    if (existing != outputOwnerBindings.end())
      return existing->correlation == correlation && existing->runtimeOwner == owner &&
             existing->runtimeGeneration == generation;
    const auto pointerReuse = std::find_if(outputOwnerBindings.begin(), outputOwnerBindings.end(),
                                           [&runtime](const auto& binding)
    {
      return binding.runtime == &runtime &&
             binding.lifecycle != TestOutputOwnerLifecycle::TERMINAL &&
             binding.lifecycle != TestOutputOwnerLifecycle::CANCELLED;
    });
    if (pointerReuse != outputOwnerBindings.end())
      return false;
    outputOwnerBindings.push_back({&runtime, correlation, owner, generation, {},
                                   TestOutputOwnerLifecycle::PREPARED});
    return true;
  }

  bool PreparePhysicalActivationPlan(
      VulkanRuntimeBundle&,
      VulkanRuntimeBundle*,
      OutputActivationPreparationTicket&) noexcept override
  {
    ++outputPlanPreflightCalls;
    return outputPlanPreflightReady;
  }

  OutputActivationProgressIdentity OutputActivationProgressState() const noexcept override
  {
    return {outputPlanPreflightRevision};
  }

  OutputActivationPreparation PrepareOutputActivation(
      VulkanRuntimeBundle& candidate,
      VulkanRuntimeBundle*,
      OutputActivationPreparationTicket& preparation,
      KODI::VIDEO::OutputActivationTransaction& reservation) noexcept override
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
    if (!RegisterOutputOwnerBinding(candidate, *correlation))
      return OutputActivationPreparation::FAILED;
    KODI::VIDEO::OutputCoordinatorActivationTicket activation;
    activation.value = ++outputActivationTicketGeneration;
    activation.transitionGeneration = correlation->transitionGeneration;
    activation.outputGeneration = correlation->transitionGeneration;
    if (outputActiveOwnerGeneration == 0)
      return OutputActivationPreparation::FAILED;
    activation.successorOwnerIdentity =
        KODI::VIDEO::OutputActiveOwnerIdentity{outputActiveOwnerGeneration++};
    reservation.correlation = *correlation;
    reservation.coordinator = activation;
    reservation.ownerBindings.correlation = *correlation;
    reservation.ownerBindings.activation = activation;
    reservation.ownerBindings.bindingRevision = outputActivationTicketGeneration;
    return OutputActivationPreparation::READY;
  }

  KODI::VIDEO::OutputActivationCommitGateResult CommitOutputActivation(
      const KODI::VIDEO::OutputActivationTransaction& reservation,
      KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
      void* commitContext) noexcept override
  {
    ++outputActivationCalls;
    outputActivationCorrelations.push_back(reservation.correlation);
    if (returnBusyOnce && !busyReturned)
    {
      busyReturned = true;
      return KODI::VIDEO::OutputActivationCommitGateResult::BUSY;
    }
    if (returnStaleAfterBusy && busyReturned && !staleReturned)
    {
      staleReturned = true;
      return KODI::VIDEO::OutputActivationCommitGateResult::STALE;
    }
    if (!reservation.IsValid() || !commitHostAndRuntime || !commitHostAndRuntime(commitContext))
      return KODI::VIDEO::OutputActivationCommitGateResult::STALE;
    if (controller)
      phaseObservedAfterRuntimeBeforeOutputCommit = controller->ActivationPhase();
    return KODI::VIDEO::OutputActivationCommitGateResult::COMMITTED;
  }

  bool Attach(VulkanRuntimeBundle& runtime) noexcept override
  {
    if (!BindNativeGraphStateFor(runtime))
      return false;
    attached.push_back(&runtime);
    return true;
  }

  bool Activate(VulkanRuntimeBundle& runtime) noexcept override
  {
    auto* const nativeState = NativeGraphStateFor(runtime);
    if (!nativeState)
      return false;
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*nativeState};
    return runtime.Activate();
  }

  bool Retire(VulkanRuntimeBundle& runtime) noexcept override
  {
    auto* const nativeState = NativeGraphStateFor(runtime);
    if (!nativeState)
      return false;
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*nativeState};
    retiredAfterQuiescence.push_back(runtime.IsQuiescent());
    retiredWithNormalQuiescence = runtime.IsQuiescent();
    retiredAfterTerminalAuthority = runtime.IsFinalShutdownTerminal();
    if (!runtime.IsFinalShutdownTerminal() &&
        (!runtime.BeginRetire() || !runtime.FinishRetire()))
      return false;
    retired.push_back(&runtime);
    return true;
  }

  void Detach(VulkanRuntimeBundle& runtime) noexcept override
  {
    auto* const nativeState = NativeGraphStateFor(runtime);
    if (nativeState)
    {
      TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*nativeState};
      detached.push_back(&runtime);
      const auto it = std::find(attached.begin(), attached.end(), &runtime);
      if (it != attached.end())
        attached.erase(it);
      return;
    }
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
    ASSERT_TRUE(controller.CurrentExecutionRuntime()->HasNativeGraph());
  }

  // Finish the fake owner's shutdown after assertions that intentionally leave work
  // outstanding, while all fake native callback states are still alive.
  void FinishMockShutdown()
  {
    host.descriptionOwnerExecutor->nextEnqueueResult.reset();
    controller.RequestShutdown();
    auto progress = VulkanRuntimeGenerationProgress::WAITING;
    for (unsigned int pass = 0; pass < 128; ++pass)
    {
      for (auto& state : host.states)
      {
        state->autoComplete = true;
        state->completedValue = state->lastTimelineSignalValue;
        state->presentFenceStatus = VK_SUCCESS;
        for (const auto& present : state->presentFences)
          state->presentFenceStatusByFence.emplace_back(present.fence, VK_SUCCESS);
      }
      while (!host.descriptionOwnerExecutor->pending.empty())
        host.descriptionOwnerExecutor->DrainOne();
      progress = controller.Progress();
      if (progress == VulkanRuntimeGenerationProgress::SHUTDOWN ||
          progress == VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED)
        break;
    }
    ASSERT_EQ(progress, VulkanRuntimeGenerationProgress::SHUTDOWN);
    EXPECT_TRUE(host.ConsumeTerminalAuthorities());
  }

  bool AcceptGuiFrame(VulkanRuntimeBundle& bundle)
  {
    auto& frame = bundle.GuiGraph()->Frame();
    return frame.BeginFrame() == VulkanGuiFrameStatus::SUCCESS &&
           frame.EndFrame() == VulkanGuiFrameStatus::SUCCESS;
  }

  VulkanRuntimeBundle* StageHeldPqVideoCandidate(bool waitUntilExecutionReady = true)
  {
    auto* const predecessor = controller.CurrentExecutionRuntime();
    if (!predecessor || !predecessor->IsActive())
      return nullptr;

    VulkanNativeOutputPolicyAuthority policyAuthority;
    if (!policyAuthority
             .RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                   KODI::VIDEO::OutputColorPrimaries::BT2020)
             .Succeeded())
      return nullptr;

    auto recipe = host.recipe;
    recipe.outputPolicy = policyAuthority.Current();
    recipe.videoRequest = VideoPreparationVideoRequest();
    recipe.videoOutputPreparationIntent.emplace();
    auto& intent = *recipe.videoOutputPreparationIntent;
    intent.sourceIdentity = {9, 41, 3};
    intent.intentGeneration = 7;
    intent.rendererLifecycleGeneration = 11;
    intent.rendererExecutionGeneration = 12;
    intent.rendererPolicyGeneration = 13;
    intent.displayPolicyGeneration = recipe.outputEnvironment.displayGeneration;
    intent.settingsPolicyGeneration = recipe.outputEnvironment.settingsGeneration;
    intent.outputPolicyAuthorityIdentity = recipe.outputPolicy.authorityIdentity;
    intent.outputPolicyGeneration = recipe.outputPolicy.generation;
    KODI::VIDEO::PresentationTargetOutputProjection projection;
    projection.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
    projection.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
    projection.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
    projection.range = predecessor->OutputPresentationTargetIdentity().output.range;
    projection.targetEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
    const auto format = KODI::VIDEO::BuildPresentationTargetFormatAlphaRequirements(projection);
    if (!format)
      return nullptr;
    const auto identity = KODI::VIDEO::BuildPresentationTargetIdentity(
        predecessor->OutputPresentationTargetIdentity().surface,
        predecessor->OutputPresentationTargetIdentity().drawable, projection, *format);
    if (!identity)
      return nullptr;
    intent.presentationTargetGeneration =
        {predecessor->OutputPresentationTargetGeneration() + 1};
    intent.presentationTargetIdentity = *identity;
    intent.desiredEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
    intent.desiredMode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
    intent.desiredOutputState = MakePqOutputState();
    intent.outputImageDescription = MakePqDescriptionContract(projection.range);
    if (!intent.IsValid())
      return nullptr;

    host.recipe = recipe;
    host.allowActiveCandidatePreparation = true;
    host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::BLOCKED;
    if (!controller.SetRecipe(recipe))
      return nullptr;

    for (unsigned int progression = 0; progression < 24; ++progression)
    {
      if (!host.states.empty())
      {
        auto& state = *host.states.back();
        state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
      }
      static_cast<void>(controller.Progress());
      auto* const candidate = controller.StagedExecutionRuntime();
      const auto observation = controller.StagedPreparationObservation();
      if (candidate && !waitUntilExecutionReady)
        return candidate;
      if (candidate && candidate->IsCandidateVideoExecutionReady() && observation &&
          observation->armState == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION)
        return candidate;
    }
    return nullptr;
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

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RevokedCandidateVideoWorkAuthorityRetiresOnlyTheExactSuccessor)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_NE(candidate, nullptr);
  const auto staleOwner = candidate->OwnerInstanceIdentity();
  ASSERT_TRUE(controller.StagedPreparationObservation());

  // Ordinary owner progression must preserve the exact candidate.
  static_cast<void>(controller.Progress());
  ASSERT_EQ(controller.StagedExecutionRuntime(), candidate);

  // Model a material adapter revocation without changing the desired recipe,
  // source epoch, timeline or physical output environment.
  host.revokedCandidateVideoWorkOwner = staleOwner.value;
  host.descriptionOwnerExecutor->nextEnqueueResult.reset();

  const auto hostCommits = host.hostActivationCommits;

  static_cast<void>(controller.Progress());

  const auto observation = controller.StagedPreparationObservation();
  EXPECT_TRUE(!observation || observation->candidateOwner != staleOwner)
      << "revoked exact candidate must leave the preparation route";
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  EXPECT_EQ(host.hostActivationCommits, hostCommits);
  EXPECT_TRUE(host.recipe.videoOutputPreparationIntent);

  // Allow accepted candidate-local work to drain. The pending desire remains
  // available to the existing staging mechanism, without a new user request.
  bool replacementObserved = false;
  for (unsigned int i = 0; i < 24; ++i)
  {
    if (!host.states.empty())
    {
      auto& state = *host.states.back();
      state.completedValue =
          std::max(state.completedValue, state.lastTimelineSignalValue);
    }

    static_cast<void>(controller.Progress());
    EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
    EXPECT_TRUE(predecessor->IsActive());

    const auto replacement = controller.StagedPreparationObservation();
    if (replacement && replacement->candidateOwner != staleOwner)
    {
      replacementObserved = true;
      break;
    }
  }

  EXPECT_TRUE(replacementObserved)
      << "revoked exact candidate must permit a fresh preparation owner";
  FinishMockShutdown();
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RevokedHeldVideoCandidateRetainsPredecessorAndPendingDesire)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(candidate, nullptr);
  ASSERT_NE(candidate, predecessor);
  ASSERT_TRUE(candidate->GuiGraph()->Frame().HasDefinedContent());
  ASSERT_EQ(controller.StagedPreparationObservation()->armState,
            VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);

  auto replacement = host.recipe;
  replacement.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  EXPECT_EQ(host.recipe.outputPolicy.encoding, KODI::VIDEO::OutputSurfaceEncoding::PQ);
  EXPECT_TRUE(host.recipe.videoRequest.has_value());

  EXPECT_EQ(candidate->State(), VulkanRuntimeState::QUIESCING);
  EXPECT_TRUE(candidate->GuiGraph()->Frame().HasDefinedContent());
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());

  static_cast<void>(controller.Progress());
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       OuterRecipeCompatibilityRevocationEmitsDefaultVisibleOperandDiagnostic)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_NE(candidate, nullptr);
  ASSERT_TRUE(host.recipe.videoRequest);
  ASSERT_FALSE(host.recipe.runtimeOutputRequest);

  constexpr std::string_view compatibilityDiagnostic{
      "VULKAN-CANDIDATE-RECIPE-COMPATIBILITY result=REVOKE_OUTER "
      "reason=RECIPE_REPLACEMENT_NOT_EXECUTION_COMPATIBLE "
      "candidateRequiresVideoExecution=true "
      "candidateHasRetainableVideoPreparation=true "
      "videoRequestPreviousPresent=true videoRequestIncomingPresent=true "
      "outputRequestPreviousPresent=false outputRequestIncomingPresent=true "
      "outputRequestEqual=false correlationBothAbsent=true policyEqual=true environmentEqual=true"};
  EXPECT_TRUE(
      KODI::UTILS::VideoDiagnosticControl::ShouldLogFormat(LOGINFO, compatibilityDiagnostic))
      << "outer-gate evidence must be visible without opt-in diagnostic filtering";

  auto incoming = host.recipe;
  incoming.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      91, KODI::WINDOWING::RuntimeOutputDomain::HDR,
      KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  host.recipe = incoming;
  ASSERT_TRUE(controller.SetRecipe(incoming));

  EXPECT_EQ(candidate->State(), VulkanRuntimeState::QUIESCING);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       HeldVideoCandidateCoalescesSupersedingSourcesToLatestExactPreparation)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_NE(candidate, nullptr);
  const auto initial = controller.StagedPreparationObservation();
  ASSERT_TRUE(initial);
  ASSERT_EQ(initial->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
  ASSERT_EQ(initial->intent.sourceIdentity.sequence, 41u);

  // Model the owner coalescing B, C and D while the first physical transition remains held.
  // The staged runtime and its physical transaction stay immutable; only the latest desired
  // exact source advances through the controller's existing recipe path.
  for (const uint64_t sequence : {42u, 43u, 44u})
  {
    auto refreshedRecipe = host.recipe;
    ASSERT_TRUE(refreshedRecipe.videoOutputPreparationIntent);
    refreshedRecipe.videoOutputPreparationIntent->sourceIdentity.sequence = sequence;
    host.recipe = refreshedRecipe;
    ASSERT_TRUE(controller.SetRecipe(refreshedRecipe));

    const auto refreshed = controller.StagedPreparationObservation();
    ASSERT_TRUE(refreshed);
    EXPECT_EQ(controller.StagedExecutionRuntime(), candidate);
    EXPECT_EQ(refreshed->candidateOwner, initial->candidateOwner);
    EXPECT_EQ(refreshed->candidateRuntimeGeneration, initial->candidateRuntimeGeneration);
    EXPECT_EQ(refreshed->intent.sourceIdentity.sequence, sequence);
    EXPECT_EQ(refreshed->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
    EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
    EXPECT_TRUE(predecessor->IsActive());
  }

  const auto refreshed = controller.StagedPreparationObservation();
  ASSERT_TRUE(refreshed);
  EXPECT_EQ(refreshed->intent.sourceIdentity.sequence, 44u);
  auto staleRecipe = host.recipe;
  ASSERT_TRUE(staleRecipe.videoOutputPreparationIntent);
  staleRecipe.videoOutputPreparationIntent->sourceIdentity.sequence = 43;
  EXPECT_FALSE(controller.SetRecipe(staleRecipe));
  const auto stillLatest = controller.StagedPreparationObservation();
  ASSERT_TRUE(stillLatest);
  EXPECT_EQ(stillLatest->intent.sourceIdentity.sequence, 44u);
  EXPECT_EQ(controller.StagedExecutionRuntime(), candidate);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RetiredStaleCandidateDoesNotWaitForActivePredecessorFoundationCommands)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_NE(candidate, nullptr);
  auto* const staleCandidate = candidate;
  const auto staleOwner = candidate->OwnerInstanceIdentity();
  const auto staleDescriptionCompletion = candidate->CandidateImageDescription()
                                              ? candidate->CandidateImageDescription()
                                                    ->GetPhysicalCompletionRecord()
                                              : nullptr;

  auto& predecessorState = *host.states.front();
  predecessorState.autoComplete = false;
  ASSERT_TRUE(AcceptGuiFrame(*predecessor));
  const auto predecessorCommands = predecessor->ObserveRuntimeCommands();
  ASSERT_GT(predecessorCommands.runtimeOutstanding, 0U);
  ASSERT_EQ(predecessorCommands.unknownOutstanding, 0U);

  auto replacement = host.recipe;
  ASSERT_TRUE(replacement.videoOutputPreparationIntent);
  ++replacement.videoOutputPreparationIntent->intentGeneration;
  ++replacement.videoOutputPreparationIntent->sourceIdentity.epoch;
  ++replacement.videoOutputPreparationIntent->sourceIdentity.timelineGeneration;
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  EXPECT_EQ(candidate->State(), VulkanRuntimeState::QUIESCING);
  const auto replacementSnapshot = host.AcquireSnapshot();
  ASSERT_TRUE(replacementSnapshot);
  EXPECT_TRUE(host.CanPrepareSuccessorWhileActive(*predecessor, replacement,
                                                  *replacementSnapshot));
  EXPECT_TRUE(predecessor->CanAcceptNewWork());

  // Candidate setup deliberately leaves the next owner-thread enqueue unavailable so tests
  // can exercise that failure independently. This retirement case supplies the exact owner
  // progression required to finish the candidate-local metadata resource.
  host.descriptionOwnerExecutor->nextEnqueueResult.reset();

  const auto staleCandidateWeak =
      TEST::VulkanRuntimeGenerationControllerTestAccess::StagedCandidate(controller);
  const auto replacementProgress = controller.Progress();
  // The first owner pass drains the candidate's accepted work. The following owner pass
  // consumes the exact image-description retirement completion before considering a new build.
  const auto retirementProgress = controller.Progress();
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  EXPECT_FALSE(predecessor->Foundation()->IsQuiescent());
  EXPECT_GT(predecessor->ObserveRuntimeCommands().runtimeOutstanding, 0U);

  auto* const replacementCandidate = controller.StagedExecutionRuntime();
  ASSERT_NE(replacementCandidate, nullptr)
      << "the pending HDR request should stage while the active predecessor still owns "
      << "Foundation commands; progress=" << static_cast<int>(replacementProgress) << '/'
      << static_cast<int>(retirementProgress);
  EXPECT_TRUE(staleCandidateWeak.expired());
  EXPECT_NE(std::find(host.retired.begin(), host.retired.end(), staleCandidate),
            host.retired.end());
  ASSERT_TRUE(staleDescriptionCompletion);
  EXPECT_TRUE(staleDescriptionCompletion->GetSnapshot().complete);
  EXPECT_EQ(host.descriptionOwnerExecutor->pending.size(), 0U);
  EXPECT_NE(replacementCandidate->OwnerInstanceIdentity(), staleOwner);
  EXPECT_NE(replacementCandidate, predecessor);
  EXPECT_EQ(replacementCandidate->State(), VulkanRuntimeState::PREPARING);
  const auto staged = controller.StagedPreparationObservation();
  ASSERT_TRUE(staged);
  EXPECT_EQ(staged->candidateOwner, replacementCandidate->OwnerInstanceIdentity());
  EXPECT_EQ(staged->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
  EXPECT_TRUE(replacementCandidate->OutputPolicy());
  EXPECT_EQ(replacementCandidate->OutputPolicy()->encoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);

  predecessorState.completedValue = predecessorState.lastTimelineSignalValue;
  static_cast<void>(predecessor->GuiGraph()->Frame().Poll());
  EXPECT_TRUE(predecessor->IsActive());
  FinishMockShutdown();
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RevocationBeforeFirstCandidateProgressSuppressesGuiMaterialization)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate(false);
  ASSERT_NE(candidate, nullptr);
  ASSERT_EQ(candidate->State(), VulkanRuntimeState::PREPARING);
  const auto staged = controller.StagedPreparationObservation();
  ASSERT_TRUE(staged);
  EXPECT_EQ(staged->candidateOwner, candidate->OwnerInstanceIdentity());
  EXPECT_EQ(staged->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
  EXPECT_FALSE(candidate->GuiGraph()->Frame().HasDefinedContent());

  auto replacement = host.recipe;
  replacement.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  EXPECT_TRUE(candidate->State() == VulkanRuntimeState::QUIESCING ||
              candidate->State() == VulkanRuntimeState::QUIESCENT);
  static_cast<void>(controller.Progress());

  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  auto* remainingCandidate = controller.StagedExecutionRuntime();
  if (remainingCandidate)
  {
    EXPECT_FALSE(remainingCandidate->GuiGraph()->Frame().HasDefinedContent());
    EXPECT_FALSE(remainingCandidate->GuiGraph()->HasOutstandingOwnership());
  }
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RevokedHeldVideoCandidateReleasesOnlyItsCompletedUnpresentedGuiLease)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(candidate, nullptr);
  ASSERT_NE(candidate, predecessor);
  const auto candidateStateBeforeRevoke = candidate->State();
  ASSERT_EQ(candidateStateBeforeRevoke, VulkanRuntimeState::PREPARING);
  const auto candidateOwner = candidate->OwnerInstanceIdentity();
  const auto candidateLifetime =
      TEST::VulkanRuntimeGenerationControllerTestAccess::StagedCandidate(controller);
  auto& candidateState = *host.states.back();

  // Candidate construction defines GUI content but does not itself submit a GUI command. Create
  // the exact unpresented lease this test is about, with fake Vulkan callbacks bound to this
  // candidate rather than the still-active predecessor.
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    ASSERT_TRUE(AcceptGuiFrame(*candidate));
    candidateState.completedValue =
        std::max(candidateState.completedValue, candidateState.lastTimelineSignalValue);
    ASSERT_EQ(candidate->GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  }
  ASSERT_GT(candidateState.lastTimelineSignalValue, 0u);
  ASSERT_TRUE(candidate->GuiGraph()->Targets().HasOutstandingOwnership());
  ASSERT_EQ(controller.StagedPreparationObservation()->armState,
            VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);

  auto replacement = host.recipe;
  replacement.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  ASSERT_EQ(candidate->State(), VulkanRuntimeState::QUIESCING);
  ASSERT_TRUE(TEST::VulkanRuntimeGenerationControllerTestAccess::
                  UnpresentedCandidateRetirementAuthorized(*candidate));

  EXPECT_TRUE(candidate->GuiGraph()->Targets().HasOutstandingOwnership());
  // Candidate setup leaves the next image-description owner enqueue unavailable so separate
  // tests can exercise that failure. This case verifies the normal completed-lease retirement.
  host.descriptionOwnerExecutor->nextEnqueueResult.reset();
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    static_cast<void>(controller.Progress());
  }
  // A candidate with no accepted composition may retire on the first owner turn.
  // The exact lifetime, rather than a fixed number of drain passes, proves retirement.
  for (unsigned pass = 0; pass < 4 && !candidateLifetime.expired(); ++pass)
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    static_cast<void>(controller.Progress());
  }

  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  auto* const remainingCandidate = controller.StagedExecutionRuntime();
  // Progress may immediately stage the replacement in storage reused by the retired bundle.
  // Verify the original owner is gone by lifetime/identity, not by comparing a raw address.
  EXPECT_TRUE(candidateLifetime.expired());
  if (remainingCandidate)
  {
    EXPECT_NE(remainingCandidate->OwnerInstanceIdentity(), candidateOwner);
  }
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RevokedHeldVideoCandidateDrainsAcceptedWorkWhileExecutionLeaseHeld)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(candidate, nullptr);
  ASSERT_NE(candidate, predecessor);
  const auto candidateStateBeforeRevoke = candidate->State();
  ASSERT_EQ(candidateStateBeforeRevoke, VulkanRuntimeState::PREPARING);
  const auto candidateOwner = candidate->OwnerInstanceIdentity();
  const auto candidateLifetime =
      TEST::VulkanRuntimeGenerationControllerTestAccess::StagedCandidate(controller);
  auto& candidateState = *host.states.back();

  // Candidate construction defines GUI content but does not itself submit a GUI command. Create
  // the exact unpresented lease this test is about, with fake Vulkan callbacks bound to this
  // candidate rather than the still-active predecessor.
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    ASSERT_TRUE(AcceptGuiFrame(*candidate));
    candidateState.completedValue =
        std::max(candidateState.completedValue, candidateState.lastTimelineSignalValue);
    ASSERT_EQ(candidate->GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);
  }
  ASSERT_GT(candidateState.lastTimelineSignalValue, 0u);
  ASSERT_TRUE(candidate->GuiGraph()->Targets().HasOutstandingOwnership());
  ASSERT_EQ(controller.StagedPreparationObservation()->armState,
            VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);

  const auto executionAuthority =
      TEST::VulkanRuntimeGenerationControllerTestAccess::ExecutionAuthority(controller);
  ASSERT_TRUE(executionAuthority);
  auto externalLease = executionAuthority->AcquireCandidate();
  ASSERT_TRUE(externalLease);
  ASSERT_EQ(externalLease.Runtime(), candidate);

  auto replacement = host.recipe;
  replacement.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  ASSERT_EQ(candidate->State(), VulkanRuntimeState::QUIESCING);
  ASSERT_TRUE(TEST::VulkanRuntimeGenerationControllerTestAccess::
                  UnpresentedCandidateRetirementAuthorized(*candidate));

  EXPECT_FALSE(executionAuthority->AcquireCandidate());
  ASSERT_TRUE(candidate->GuiGraph()->Targets().HasOutstandingOwnership());
  host.descriptionOwnerExecutor->nextEnqueueResult.reset();

  // Owner progression must drain candidate-local work even while an independently
  // held execution lease prevents destruction of the runtime.
  for (unsigned int pass = 0; pass < 2; ++pass)
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    static_cast<void>(controller.Progress());
  }
  EXPECT_FALSE(candidate->GuiGraph()->HasOutstandingOwnership())
      << "REVOKED_CANDIDATE_MUST_DRAIN_WITH_EXECUTION_LEASE";
  EXPECT_FALSE(candidateLifetime.expired());
  EXPECT_EQ(std::count(host.retired.begin(), host.retired.end(), candidate), 0);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());

  externalLease = {};
  for (unsigned int pass = 0; pass < 4 && !candidateLifetime.expired(); ++pass)
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    static_cast<void>(controller.Progress());
  }

  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  auto* const remainingCandidate = controller.StagedExecutionRuntime();
  // Progress may immediately stage the replacement in storage reused by the retired bundle.
  // Verify the original owner is gone by lifetime/identity, not by comparing a raw address.
  EXPECT_TRUE(candidateLifetime.expired());
  if (remainingCandidate)
  {
    EXPECT_NE(remainingCandidate->OwnerInstanceIdentity(), candidateOwner);
  }
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RevokedHeldVideoCandidateWaitsForExactGuiGpuCompletion)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(candidate, nullptr);
  ASSERT_NE(candidate, predecessor);
  auto& candidateState = *host.states.back();

  candidateState.autoComplete = false;
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    candidate->ProgressCandidateVideoExecution();
    ASSERT_TRUE(AcceptGuiFrame(*candidate));
  }
  ASSERT_GT(candidateState.lastTimelineSignalValue, candidateState.completedValue);

  auto replacement = host.recipe;
  replacement.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  ASSERT_EQ(candidate->State(), VulkanRuntimeState::QUIESCING);
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    static_cast<void>(controller.Progress());
  }
  EXPECT_TRUE(candidate->GuiGraph()->HasOutstandingOwnership());
  EXPECT_TRUE(candidate->ObserveOutstandingOwnership().gui);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);

  candidateState.completedValue = candidateState.lastTimelineSignalValue;
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    static_cast<void>(controller.Progress());
  }
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  auto* const remainingCandidate = controller.StagedExecutionRuntime();
  if (remainingCandidate)
  {
    EXPECT_FALSE(remainingCandidate->GuiGraph()->HasOutstandingOwnership());
  }
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       VideoCandidateWithoutBridgeInputCannotAdmitGuiOnlyComposition)
{
  ASSERT_NE(GetVulkanVideoDiagnosticMode(), VulkanVideoDiagnosticMode::VIDEO_ONLY);
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(candidate, nullptr);
  ASSERT_NE(candidate, predecessor);
  ASSERT_TRUE(candidate->IsCandidateVideoExecutionReady());
  ASSERT_TRUE(candidate->RequiresCandidateVideoExecution());
  ASSERT_TRUE(candidate->GuiGraph()->Frame().HasDefinedContent());
  ASSERT_FALSE(candidate->HasPresentedVideoFrame());
  ASSERT_FALSE(candidate->IsVideoFrameExpected());
  auto* const timeline = TEST::NativeGraphStateForDevice(candidate->Foundation()->Device().Get());
  ASSERT_NE(timeline, nullptr);

  // The bridge may not yet have run, or may temporarily clear its expectation.
  // Neither observation changes the staged video preparation contract.
  for (const bool expected : {false, true, false})
  {
    ASSERT_TRUE(candidate->SetPresentedVideoFrame(expected, std::nullopt));
    timeline->completedValue = timeline->lastTimelineSignalValue;
    {
      TEST::ScopedNativeGraphStateBinding binding{*timeline};
      candidate->ProgressCandidateVideoExecution();
    }
    ASSERT_EQ(candidate->FrameCoordinator()->State(),
              VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
        << "CANDIDATE_VIDEO_PARTICIPATION: no source-less transaction may start";
    ASSERT_FALSE(candidate->CompositionGraph()->HasOutstandingOwnership())
        << "CANDIDATE_VIDEO_PARTICIPATION: no composition without exact video";
    ASSERT_FALSE(candidate->PqOutputGraph()->Targets().HasOutstandingOwnership())
        << "CANDIDATE_VIDEO_PARTICIPATION: no source-less PQ output";
    ASSERT_FALSE(candidate->HasCompletedPqOutputForPresentation())
        << "CANDIDATE_VIDEO_PARTICIPATION: no completed source-less PQ output";
    ASSERT_EQ(candidate->FrameCoordinator()->LastCompositionDecisionForDiagnostics(),
              static_cast<int>(VulkanVideoAdmissionRejection::NO_VIDEO_FRAME))
        << "CANDIDATE_VIDEO_PARTICIPATION: exact frame must remain the admission gate";
    EXPECT_EQ(candidate->IsVideoFrameExpected(), expected)
        << "the observed playback expectation must remain independent";
    EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
    EXPECT_TRUE(predecessor->IsActive());
    ASSERT_TRUE(controller.StagedPreparationObservation());
    EXPECT_EQ(controller.StagedPreparationObservation()->armState,
              VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
  }
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ExecutionReadyPqPreparationStaysPresentationHeldUntilExactFrameBinding)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->IsActive());
  const auto initialHostActivationCalls = host.hostActivationPrepareCalls;
  const auto initialOutputActivationCalls = host.outputActivationCalls;
  const auto initialCandidatePublicationCalls = host.candidatePublicationPrepareCalls;

  VulkanNativeOutputPolicyAuthority policyAuthority;
  ASSERT_TRUE(policyAuthority
                  .RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                        KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());

  auto recipe = host.recipe;
  recipe.outputPolicy = policyAuthority.Current();
  recipe.videoRequest = VideoPreparationVideoRequest();
  recipe.videoOutputPreparationIntent.emplace();
  auto& intent = *recipe.videoOutputPreparationIntent;
  intent.sourceIdentity = {9, 41, 3};
  intent.intentGeneration = 7;
  intent.rendererLifecycleGeneration = 11;
  intent.rendererExecutionGeneration = 12;
  intent.rendererPolicyGeneration = 13;
  intent.displayPolicyGeneration = recipe.outputEnvironment.displayGeneration;
  intent.settingsPolicyGeneration = recipe.outputEnvironment.settingsGeneration;
  intent.outputPolicyAuthorityIdentity = recipe.outputPolicy.authorityIdentity;
  intent.outputPolicyGeneration = recipe.outputPolicy.generation;
  KODI::VIDEO::PresentationTargetOutputProjection pqProjection;
  pqProjection.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  pqProjection.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  pqProjection.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  pqProjection.range = predecessor->OutputPresentationTargetIdentity().output.range;
  pqProjection.targetEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  const auto pqFormat = KODI::VIDEO::BuildPresentationTargetFormatAlphaRequirements(pqProjection);
  ASSERT_TRUE(pqFormat);
  const auto pqIdentity = KODI::VIDEO::BuildPresentationTargetIdentity(
      predecessor->OutputPresentationTargetIdentity().surface,
      predecessor->OutputPresentationTargetIdentity().drawable, pqProjection, *pqFormat);
  ASSERT_TRUE(pqIdentity);
  intent.presentationTargetGeneration = {predecessor->OutputPresentationTargetGeneration() + 1};
  intent.presentationTargetIdentity = *pqIdentity;
  intent.desiredEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  intent.desiredMode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  intent.desiredOutputState = MakePqOutputState();
  intent.outputImageDescription = MakePqDescriptionContract(pqProjection.range);
  ASSERT_TRUE(intent.IsValid());
  host.recipe = recipe;
  host.allowActiveCandidatePreparation = true;
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::ELIGIBLE;
  ASSERT_TRUE(controller.SetRecipe(recipe));

  VulkanRuntimeBundle* candidate = nullptr;
  auto lastProgress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int attempt = 0; attempt < 8; ++attempt)
  {
    if (!host.states.empty())
    {
      auto& state = *host.states.back();
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    }
    lastProgress = controller.Progress();
    candidate = controller.StagedExecutionRuntime();
    if (candidate && candidate->IsCandidateVideoExecutionReady())
      break;
  }

  ASSERT_NE(candidate, nullptr);
  ASSERT_NE(candidate, predecessor);
  ASSERT_NE(candidate->VideoGraph(), nullptr);
  ASSERT_NE(candidate->PqOutputGraph(), nullptr);
  ASSERT_NE(candidate->PqPresentationGraph(), nullptr);
  ASSERT_TRUE(candidate->IsCandidateVideoExecutionReady())
      << "progress=" << static_cast<int>(lastProgress)
      << " runtimeState=" << static_cast<int>(candidate->State())
      << " guiFrameState=" << static_cast<int>(candidate->GuiGraph()->Frame().State())
      << " guiContent=" << candidate->GuiGraph()->Frame().HasCurrentContent()
      << " signal=" << host.states.back()->lastTimelineSignalValue
      << " completed=" << host.states.back()->completedValue
      << " coordinator=" << static_cast<int>(candidate->FrameCoordinator()->State());
  // Candidate execution readiness does not admit a source-less output transaction.
  EXPECT_FALSE(candidate->PqOutputGraph()->Targets().HasOutstandingOwnership());
  ASSERT_NE(candidate->PqOutputGraph()->FusedExecutor(), nullptr);
  EXPECT_EQ(candidate->PqOutputGraph()->FusedExecutor()->State(),
            VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(candidate->PqOutputGraph()->Publication().HasCurrent());
  EXPECT_FALSE(candidate->HasCompletedPqOutputForPresentation());

  const auto staged = controller.StagedPreparationObservation();
  ASSERT_TRUE(staged);
  EXPECT_EQ(staged->intent, intent);
  EXPECT_EQ(staged->candidateOwner, candidate->OwnerInstanceIdentity());
  EXPECT_EQ(staged->candidateRuntimeGeneration, candidate->Generation());
  ASSERT_TRUE(staged->realizationKey);
  EXPECT_EQ(staged->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);

  auto executionAuthority =
      KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
          ExecutionAuthority(controller);
  ASSERT_NE(executionAuthority, nullptr);
  const auto execution = executionAuthority->ObserveExecution();
  ASSERT_TRUE(execution.candidate.published);
  EXPECT_TRUE(execution.candidate.executable);
  EXPECT_TRUE(execution.active.published);
  EXPECT_EQ(execution.active.owner, predecessor->OwnerInstanceIdentity());
  EXPECT_NE(execution.active.owner, execution.candidate.owner);

  KODI::VIDEO::VideoOutputColorState pqOutput;
  pqOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  pqOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  pqOutput.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  pqOutput.renderTarget.peakLuminanceNits = 1000.0F;
  pqOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(pqOutput));
  const auto outputRoutes = executionAuthority->ObserveExecutionForOutput(pqOutput);
  EXPECT_FALSE(outputRoutes.active.matchesRequestedOutput);
  EXPECT_TRUE(outputRoutes.candidate.matchesRequestedOutput);
  auto executionLease = executionAuthority->AcquireExecutableForOutput(pqOutput);
  ASSERT_TRUE(executionLease);
  EXPECT_EQ(executionLease.Runtime(), candidate);
  EXPECT_EQ(executionLease.SelectedRoute(), VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE);

  // Deliberately inject a source-less composition at the lower-level coordinator boundary.
  // Normal candidate progression no longer admits this invalid participant combination.
  // Keep this adversarial fixture to prove that even completed source-less output cannot arm T.
  auto& candidateState = *host.states.back();
  ASSERT_EQ(candidate->GuiGraph()->Frame().BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(candidate->GuiGraph()->Frame().EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  candidateState.completedValue =
      std::max(candidateState.completedValue, candidateState.lastTimelineSignalValue);
  ASSERT_EQ(candidate->GuiGraph()->Frame().Poll(), VulkanGuiConsumerStatus::RECORDED);

  VulkanRuntimeFrameInput candidateFrame;
  candidateFrame.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                             KODI::VIDEO::GuiColorPrimaries::BT709,
                             KODI::VIDEO::GuiColorTransfer::LINEAR,
                             KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  candidateFrame.guiReferenceWhiteIsSdr = true;
  candidateFrame.guiPremultipliedAlpha = true;
  ASSERT_TRUE(candidate->OutputEnvironment());
  candidateFrame.guiReferenceWhiteNits =
      candidate->OutputEnvironment()->guiReferenceWhiteNits;
  candidateFrame.outputTransform = candidate->OutputTransform();
  candidateFrame.outputTransformGeneration = candidate->OutputTransformGeneration();
  // This candidate is execution-ready but deliberately held before WSI activation.
  // Its output uses the reserved pre-presentation identity, not a physical swapchain.
  ASSERT_EQ(candidate->SwapchainGeneration(), 0U);
  ASSERT_EQ(candidate->RealizationGeneration(), 0U);
  ASSERT_TRUE(candidate->HasQualifiedPrePresentationPqVideoOutput());
  candidateFrame.realizationGeneration = candidate->OutputRealizationGenerationForExecution();
  ASSERT_EQ(candidateFrame.realizationGeneration,
            VulkanRuntimeBundle::PRE_PRESENTATION_OUTPUT_REALIZATION_GENERATION);
  candidateFrame.compositionMode = VulkanCompositionMode::GUI_ONLY;
  const bool guiDefinedBeforeAdvance = candidate->GuiGraph()->Frame().HasDefinedContent();
  const bool guiPublishedBeforeAdvance =
      candidate->GuiGraph()->Frame().ObserveCurrentContent().has_value();
  ASSERT_EQ(candidate->FrameCoordinator()->Advance(candidateFrame),
            VulkanRuntimeFrameCoordinatorStatus::PENDING)
      << "guiDefinedBeforeAdvance=" << guiDefinedBeforeAdvance
      << " guiPublishedBeforeAdvance=" << guiPublishedBeforeAdvance
      << " guiState=" << static_cast<int>(candidate->GuiGraph()->Frame().State())
      << " fusedFailure=" << candidate->FrameCoordinator()->LastFusedOutputFailureForDiagnostics();
  auto* const timeline = TEST::NativeGraphStateForDevice(candidate->Foundation()->Device().Get());
  ASSERT_NE(timeline, nullptr);
  for (unsigned pass = 0; pass < 8 &&
       candidate->FrameCoordinator()->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING;
       ++pass)
  {
    timeline->completedValue = timeline->lastTimelineSignalValue;
    candidateState.completedValue = candidateState.lastTimelineSignalValue;
    static_cast<void>(candidate->FrameCoordinator()->Reconcile());
  }
  ASSERT_EQ(candidate->FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(candidate->HasCompletedPqOutputForPresentation());
  ASSERT_TRUE(candidate->PqOutputGraph()->Publication().Current());
  const auto& heldPqOutput = *candidate->PqOutputGraph()->Publication().Current();
  ASSERT_TRUE(heldPqOutput.IsValid());
  EXPECT_EQ(heldPqOutput.candidate, candidate->OwnerInstanceIdentity());
  EXPECT_EQ(heldPqOutput.runtimeGeneration, candidate->Generation());
  EXPECT_FALSE(heldPqOutput.videoSourceIdentity);
  EXPECT_FALSE(heldPqOutput.workTicket);
  EXPECT_FALSE(candidate->PqPresentationGraph()->HasSubmittedPresentationWork());
  EXPECT_FALSE(candidate->PqPresentationGraph()->ActivePermit());
  EXPECT_TRUE(candidate->PqOutputGraph()->Targets().HasOutstandingOwnership());

  // PQ output completion does not relax the presentation hold.
  EXPECT_EQ(host.PresentationEligibility(*candidate),
            VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.StagedExecutionRuntime(), candidate);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(host.hostActivationPrepareCalls, initialHostActivationCalls);
  EXPECT_EQ(host.outputActivationCalls, initialOutputActivationCalls);
  EXPECT_EQ(host.candidatePublicationPrepareCalls, initialCandidatePublicationCalls);

  const auto expectHeldWithoutActivation = [&]() {
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
    EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
    EXPECT_EQ(controller.StagedExecutionRuntime(), candidate);
    EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
    const auto observation = controller.StagedPreparationObservation();
    ASSERT_TRUE(observation);
    EXPECT_EQ(observation->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
    EXPECT_EQ(host.hostActivationPrepareCalls, initialHostActivationCalls);
    EXPECT_EQ(host.outputActivationCalls, initialOutputActivationCalls);
    EXPECT_EQ(host.candidatePublicationPrepareCalls, initialCandidatePublicationCalls);
  };
  // No binding, and each non-exact binding variant, leaves the completed candidate held.
  expectHeldWithoutActivation();

  KODI::VIDEO::OutputPresentationAuthorization authorization;
  authorization.owner = KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION;
  authorization.identity = intent.sourceIdentity;
  authorization.identity.sequence += 6;
  authorization.handle = RenderFrameHandle{4, 5};
  authorization.rendererGeneration = intent.rendererPolicyGeneration;
  authorization.displayGeneration = intent.displayPolicyGeneration;
  authorization.settingsGeneration = intent.settingsPolicyGeneration;
  ASSERT_TRUE(authorization.IsValid());
  EXPECT_NE(authorization.identity.sequence, intent.sourceIdentity.sequence);

  VulkanVideoOutputPresentationBinding binding;
  binding.intent = intent;
  binding.authorization = authorization;
  binding.coordinatorRequest.code = KODI::VIDEO::OutputCoordinatorResultCode::REQUESTED;
  binding.coordinatorRequest.transitionGeneration = 28;
  binding.coordinatorRequest.correlation = KODI::VIDEO::OutputTransitionCorrelation{{0x712}, 28};
  binding.candidateOwner = candidate->OwnerInstanceIdentity();
  binding.candidateRuntimeGeneration = candidate->Generation();
  binding.realizationKey = staged->realizationKey;
  ASSERT_TRUE(binding.IsValid());

  auto mismatched = binding;
  ++mismatched.authorization.identity.timelineGeneration;
  EXPECT_FALSE(mismatched.IsValid());
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(mismatched));
  expectHeldWithoutActivation();

  auto wrongEpoch = binding;
  ++wrongEpoch.authorization.identity.epoch;
  EXPECT_FALSE(wrongEpoch.IsValid());
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(wrongEpoch));
  expectHeldWithoutActivation();

  auto stalePtaGeneration = binding;
  ++stalePtaGeneration.intent.presentationTargetGeneration.value;
  EXPECT_TRUE(stalePtaGeneration.IsValid());
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(stalePtaGeneration));
  expectHeldWithoutActivation();

  auto wrongPtaIdentity = binding;
  ++wrongPtaIdentity.intent.presentationTargetIdentity.drawable.value;
  EXPECT_TRUE(wrongPtaIdentity.IsValid());
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(wrongPtaIdentity));
  expectHeldWithoutActivation();

  auto wrongCandidate = binding;
  ++wrongCandidate.candidateRuntimeGeneration;
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(wrongCandidate));
  expectHeldWithoutActivation();

  auto inconsistentCoordinatorResult = binding;
  ++inconsistentCoordinatorResult.coordinatorRequest.transitionGeneration;
  EXPECT_FALSE(inconsistentCoordinatorResult.IsValid());
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(inconsistentCoordinatorResult));
  expectHeldWithoutActivation();

  auto staleIntent = binding;
  --staleIntent.intent.intentGeneration;
  EXPECT_TRUE(staleIntent.IsValid());
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(staleIntent));
  expectHeldWithoutActivation();

  auto otherCandidate = binding;
  otherCandidate.candidateOwner.value += 100;
  EXPECT_TRUE(otherCandidate.IsValid());
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(otherCandidate));
  expectHeldWithoutActivation();

  // Even the exact binding cannot arm T while the candidate has composed only GUI_ONLY output:
  // T is sealed only once the candidate compositor has admitted that exact picture, so a later
  // accepted composition can never overtake it. The candidate stays held, with no provenance
  // recorded and no change to the recipe's output correlation. Arming after admission, and the
  // activation that follows, are covered by the joined production-path transition tests.
  EXPECT_FALSE(candidate->CanSealFirstCandidateCompositionSource(authorization.identity));
  EXPECT_FALSE(controller.ArmStagedCandidateForPresentation(binding));
  EXPECT_FALSE(candidate->OutputTransitionProvenance());
  expectHeldWithoutActivation();
  EXPECT_EQ(host.outputActivationCalls, initialOutputActivationCalls);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.StagedExecutionRuntime(), candidate);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       VideoGuiPqApplicationRequestReplacesTheStaleStartupSdrRequest)
{
  VulkanNativeOutputPolicyAuthority policyAuthority;
  const auto pqPolicy = policyAuthority.RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_TRUE(pqPolicy.Succeeded());

  auto recipe = host.recipe;
  recipe.outputPolicy = pqPolicy.snapshot;
  recipe.runtimeOutputRequest =
      KODI::WINDOWING::RuntimeOutputRequest{51, KODI::WINDOWING::RuntimeOutputDomain::HDR,
                                            KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  ASSERT_TRUE(controller.SetRecipe(recipe));

  auto contradictory = recipe;
  contradictory.runtimeOutputRequest =
      KODI::WINDOWING::RuntimeOutputRequest{50, KODI::WINDOWING::RuntimeOutputDomain::SDR,
                                            KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  EXPECT_FALSE(controller.SetRecipe(contradictory));
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       GuiOnlyRuntimeOutputRequestStagesExactPqCandidateWithoutPromotingIt)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->IsActive());
  ASSERT_EQ(predecessor->OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);

  VulkanNativeOutputPolicyAuthority policyAuthority;
  ASSERT_TRUE(policyAuthority
                  .RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                        KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());

  auto recipe = host.recipe;
  recipe.outputPolicy = policyAuthority.Current();
  recipe.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      41, KODI::WINDOWING::RuntimeOutputDomain::HDR,
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  host.recipe = recipe;
  host.allowActiveCandidatePreparation = true;
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::ELIGIBLE;
  ASSERT_TRUE(controller.SetRecipe(recipe));

  for (unsigned int attempt = 0; attempt < 12; ++attempt)
  {
    if (!host.states.empty())
    {
      auto& state = *host.states.back();
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    }
    static_cast<void>(controller.Progress());
    if (controller.StagedOutputRequestObservation())
      break;
  }

  const auto staged = controller.StagedOutputRequestObservation();
  ASSERT_TRUE(staged);
  EXPECT_EQ(staged->request, *recipe.runtimeOutputRequest);
  EXPECT_EQ(staged->candidateOwner,
            controller.StagedExecutionRuntime()->OwnerInstanceIdentity());
  EXPECT_EQ(staged->candidateRuntimeGeneration,
            controller.StagedExecutionRuntime()->Generation());
  EXPECT_EQ(staged->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
  ASSERT_TRUE(staged->sigtQualification);
  EXPECT_TRUE(staged->sigtQualification->IsValidFor(staged->request));
  EXPECT_TRUE(staged->sigtQualification->surfaceQualified);
  EXPECT_TRUE(staged->sigtQualification->imageDescriptionQualified);
  EXPECT_TRUE(staged->sigtQualification->guiQualified);
  EXPECT_EQ(staged->sigtQualification->videoRenderTarget,
            VulkanRuntimeStagedOutputRequestObservation::SigtQualification::
                VideoRenderTargetRequirement::NOT_REQUIRED);
  EXPECT_EQ(staged->sigtQualification->presentationGeneration.value,
            controller.StagedExecutionRuntime()->OutputPresentationTargetGeneration());
  EXPECT_EQ(staged->sigtQualification->presentationIdentity,
            controller.StagedExecutionRuntime()->OutputPresentationTargetIdentity());
  auto supersededRequest = staged->request;
  ++supersededRequest.generation;
  EXPECT_FALSE(staged->sigtQualification->IsValidFor(supersededRequest));
  auto sdrRequest = staged->request;
  sdrRequest.domain = KODI::WINDOWING::RuntimeOutputDomain::SDR;
  EXPECT_FALSE(staged->sigtQualification->IsValidFor(sdrRequest));
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  EXPECT_EQ(host.outputActivationCalls, 0U);
  EXPECT_EQ(host.runtimePublishedCalls, 1U);

}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       HdrEnvironmentSuccessorStagesWhileSdrPredecessorCommandsRemainOutstanding)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->IsActive());
  ASSERT_EQ(predecessor->OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);

  auto& predecessorState = *host.states.front();
  predecessorState.autoComplete = false;
  ASSERT_TRUE(AcceptGuiFrame(*predecessor));
  ASSERT_GT(predecessor->ObserveRuntimeCommands().runtimeOutstanding, 0U);

  VulkanNativeOutputPolicyAuthority policyAuthority;
  ASSERT_TRUE(policyAuthority
                  .RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                        KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());

  auto recipe = host.recipe;
  recipe.outputPolicy = policyAuthority.Current();
  recipe.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  recipe.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      43, KODI::WINDOWING::RuntimeOutputDomain::HDR,
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  host.recipe = recipe;
  host.allowActiveCandidatePreparation = true;
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::BLOCKED;
  ASSERT_TRUE(controller.SetRecipe(recipe));

  for (unsigned int progression = 0; progression < 12; ++progression)
  {
    if (!host.states.empty())
    {
      auto& state = *host.states.back();
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    }
    static_cast<void>(controller.Progress());
    if (controller.StagedOutputRequestObservation())
      break;
  }

  const auto staged = controller.StagedOutputRequestObservation();
  ASSERT_TRUE(staged);
  ASSERT_NE(controller.StagedExecutionRuntime(), nullptr);
  auto* const candidate = controller.StagedExecutionRuntime();
  ASSERT_TRUE(candidate->OutputEnvironment());
  EXPECT_EQ(candidate->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 2}));
  ASSERT_TRUE(candidate->OutputPolicy());
  EXPECT_EQ(candidate->OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::PQ);
  EXPECT_EQ(staged->request, *recipe.runtimeOutputRequest);
  EXPECT_EQ(staged->candidateOwner, candidate->OwnerInstanceIdentity());
  EXPECT_EQ(staged->candidateRuntimeGeneration, candidate->Generation());
  EXPECT_EQ(staged->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
  ASSERT_TRUE(staged->sigtQualification);
  EXPECT_TRUE(staged->sigtQualification->IsValidFor(*recipe.runtimeOutputRequest));

  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  EXPECT_EQ(predecessor->OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);
  EXPECT_FALSE(predecessor->Foundation()->IsQuiescent());
  EXPECT_GT(predecessor->ObserveRuntimeCommands().runtimeOutstanding, 0U);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);

  FinishMockShutdown();
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       UnstageableGuiOnlyOutputRequestDoesNotQuiescePhysicalPredecessor)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->IsActive());
  ASSERT_EQ(predecessor->OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::SDR);
  EXPECT_FALSE(predecessor->OutputTransform().runtimeOutputRequest);

  VulkanNativeOutputPolicyAuthority policyAuthority;
  const auto pqPolicy = policyAuthority.RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_TRUE(pqPolicy.Succeeded());

  auto requestedRecipe = host.recipe;
  requestedRecipe.outputPolicy = pqPolicy.snapshot;
  requestedRecipe.runtimeOutputRequest = KODI::WINDOWING::RuntimeOutputRequest{
      42, KODI::WINDOWING::RuntimeOutputDomain::HDR,
      KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY};
  host.recipe = requestedRecipe;
  // Model temporary platform pressure: the exact PQ target/candidate cannot be built beside the
  // current physical target yet. The output request must remain desired, not fall through to the
  // legacy generic replacement path that closes the only physical predecessor.
  host.allowActiveCandidatePreparation = false;
  ASSERT_TRUE(controller.SetRecipe(requestedRecipe));

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(controller.StagedExecutionRuntime(), nullptr);
  EXPECT_FALSE(controller.StagedOutputRequestObservation());
  EXPECT_EQ(host.outputActivationCalls, 0U);
  EXPECT_EQ(host.runtimePublishedCalls, 1U);

  // The desired HDR request remains live. Once the exact candidate prerequisites return, it
  // must progress through the normal held-candidate path without retiring or promoting over
  // the still-active SDR physical predecessor.
  host.allowActiveCandidatePreparation = true;
  for (unsigned int attempt = 0; attempt < 12; ++attempt)
  {
    if (!host.states.empty())
    {
      auto& state = *host.states.back();
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    }
    static_cast<void>(controller.Progress());
    if (controller.StagedOutputRequestObservation())
      break;
  }
  const auto staged = controller.StagedOutputRequestObservation();
  ASSERT_TRUE(staged);
  EXPECT_EQ(staged->request, *requestedRecipe.runtimeOutputRequest);
  EXPECT_EQ(staged->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
  ASSERT_NE(controller.StagedExecutionRuntime(), nullptr);
  EXPECT_EQ(staged->candidateOwner,
            controller.StagedExecutionRuntime()->OwnerInstanceIdentity());
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(host.outputActivationCalls, 0U);
  EXPECT_EQ(host.runtimePublishedCalls, 1U);

}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       StopRecipeCancelsHeldPqCandidateAndPreservesActiveSdrPredecessor)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->IsActive());
  const auto idleSdrRecipe = host.recipe;
  const auto initialHostActivationCalls = host.hostActivationPrepareCalls;
  const auto initialOutputActivationCalls = host.outputActivationCalls;
  const auto initialCandidatePublicationCalls = host.candidatePublicationPrepareCalls;

  VulkanNativeOutputPolicyAuthority policyAuthority;
  const auto pqPolicy = policyAuthority.RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding::PQ, KODI::VIDEO::OutputColorPrimaries::BT2020);
  ASSERT_TRUE(pqPolicy.Succeeded());
  auto pqRecipe = idleSdrRecipe;
  pqRecipe.outputPolicy = pqPolicy.snapshot;
  pqRecipe.videoRequest = VideoPreparationVideoRequest();
  pqRecipe.videoOutputPreparationIntent.emplace();
  auto& intent = *pqRecipe.videoOutputPreparationIntent;
  intent.sourceIdentity = {9, 51, 4};
  intent.intentGeneration = 8;
  intent.rendererLifecycleGeneration = 12;
  intent.rendererExecutionGeneration = 13;
  intent.rendererPolicyGeneration = 14;
  intent.displayPolicyGeneration = pqRecipe.outputEnvironment.displayGeneration;
  intent.settingsPolicyGeneration = pqRecipe.outputEnvironment.settingsGeneration;
  intent.outputPolicyAuthorityIdentity = pqRecipe.outputPolicy.authorityIdentity;
  intent.outputPolicyGeneration = pqRecipe.outputPolicy.generation;
  KODI::VIDEO::PresentationTargetOutputProjection pqProjection;
  pqProjection.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  pqProjection.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  pqProjection.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  pqProjection.range = predecessor->OutputPresentationTargetIdentity().output.range;
  pqProjection.targetEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  const auto pqFormat = KODI::VIDEO::BuildPresentationTargetFormatAlphaRequirements(pqProjection);
  ASSERT_TRUE(pqFormat);
  const auto pqIdentity = KODI::VIDEO::BuildPresentationTargetIdentity(
      predecessor->OutputPresentationTargetIdentity().surface,
      predecessor->OutputPresentationTargetIdentity().drawable, pqProjection, *pqFormat);
  ASSERT_TRUE(pqIdentity);
  intent.presentationTargetGeneration = {predecessor->OutputPresentationTargetGeneration() + 1};
  intent.presentationTargetIdentity = *pqIdentity;
  intent.desiredEncoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  intent.desiredMode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  intent.desiredOutputState = MakePqOutputState();
  intent.outputImageDescription = MakePqDescriptionContract(pqProjection.range);
  ASSERT_TRUE(intent.IsValid());
  host.recipe = pqRecipe;
  host.allowActiveCandidatePreparation = true;
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::ELIGIBLE;
  ASSERT_TRUE(controller.SetRecipe(pqRecipe));

  VulkanRuntimeBundle* candidate = nullptr;
  for (unsigned int attempt = 0; attempt < 8; ++attempt)
  {
    if (!host.states.empty())
    {
      auto& state = *host.states.back();
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    }
    static_cast<void>(controller.Progress());
    candidate = controller.StagedExecutionRuntime();
    if (candidate && candidate->IsCandidateVideoExecutionReady())
      break;
  }

  ASSERT_NE(candidate, nullptr);
  ASSERT_NE(candidate, predecessor);
  ASSERT_TRUE(candidate->IsCandidateVideoExecutionReady());
  const auto staged = controller.StagedPreparationObservation();
  ASSERT_TRUE(staged);
  EXPECT_EQ(staged->armState, VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);

  // Renderer shutdown publishes its canonical idle-SDR recipe, clearing both the video request
  // and preparation intent. SetRecipe revokes the exact uncommitted candidate immediately; it
  // does not disturb the physically current SDR execution predecessor.
  ASSERT_TRUE(controller.SetRecipe(idleSdrRecipe));
  EXPECT_EQ(controller.StagedExecutionRuntime(), nullptr);
  EXPECT_FALSE(controller.StagedPreparationObservation());
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(host.hostActivationPrepareCalls, initialHostActivationCalls);
  EXPECT_EQ(host.outputActivationCalls, initialOutputActivationCalls);
  EXPECT_EQ(host.candidatePublicationPrepareCalls, initialCandidatePublicationCalls);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.StagedExecutionRuntime(), nullptr);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RetainedRuntimeWithoutCandidateImageDescriptionHasNoExtraRetirementRequirement)
{
  auto* const runtime = controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime, nullptr);
  EXPECT_EQ(runtime->CandidateImageDescription(), nullptr);
  EXPECT_EQ(runtime->ProgressCandidateImageDescriptionRetirement(),
            VulkanRuntimeCandidateImageDescriptionRetirementStatus::NOT_REQUIRED);
  EXPECT_TRUE(runtime->IsCandidateImageDescriptionRetirementTerminal());

  host.drawableGeneration = 2;
  ASSERT_TRUE(DrainUntilGeneration(2));
  ASSERT_EQ(host.retired.size(), 1U);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 2U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       FinalShutdownUsesDeviceAuthorityWithoutFabricatingCommandPoolQuiescence)
{
  auto* const runtime = controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime, nullptr);
  auto foundation = runtime->FoundationDomain();
  ASSERT_TRUE(foundation);
  auto& state = *host.states.front();
  state.autoComplete = false;

  VulkanCommandRecording recording;
  const auto identity = foundation->Device().ExecutionContext();
  ASSERT_EQ(foundation->Commands().Begin(recording, identity),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(foundation->Commands().End(recording, identity), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(foundation->Commands().Submit(recording, identity, foundation->Completion(), token),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_TRUE(token.IsValid());
  ASSERT_FALSE(foundation->IsQuiescent());

  // Completion evidence is deliberately unavailable, while the terminal device wait itself is
  // successful. Final shutdown must use the distinct device authority, destroy WSI in order, and
  // never rewrite the submitted command slot into normal COMPLETE/FREE state.
  state.waitResult = VK_ERROR_DEVICE_LOST;
  controller.RequestShutdown();
  EXPECT_EQ(controller.ProgressFinalShutdown(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(host.terminalAuthorityAttempts, 1U);
  EXPECT_EQ(host.terminalRuntimeFinalizations, 1U);
  EXPECT_TRUE(host.retiredAfterTerminalAuthority);
  EXPECT_FALSE(host.retiredWithNormalQuiescence);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_FALSE(foundation->Commands().IsQuiescent());
  EXPECT_FALSE(foundation->IsQuiescent());
  EXPECT_EQ(state.shutdownEvents,
            (std::vector<std::string>{"device_idle", "swapchain", "surface"}));

  ASSERT_TRUE(host.ConsumeTerminalAuthorities());
  EXPECT_FALSE(foundation->Commands().IsQuiescent());
  EXPECT_FALSE(foundation->IsQuiescent());
  EXPECT_EQ(state.shutdownEvents,
            (std::vector<std::string>{"device_idle", "swapchain", "surface"}));
  EXPECT_EQ(controller.ProgressFinalShutdown(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(host.terminalAuthorityAttempts, 1U);
  foundation.reset();
  EXPECT_EQ(state.shutdownEvents,
            (std::vector<std::string>{"device_idle", "swapchain", "surface", "device",
                                      "instance"}));
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       WaylandHostRequiresCandidateOwnerTaskCompletionBeforeTerminal)
{
  using namespace KODI::WINDOWING::WAYLAND;

  CWinSystemWaylandVulkan waylandHost;
  auto guiRetirementCoordinator =
      std::make_shared<CWaylandActiveOutputTransactionCoordinator>();
  KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess::
      SetGuiCompositeRetirementCoordinatorForTesting(waylandHost, guiRetirementCoordinator);
  ASSERT_TRUE(KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess::
                  EstablishOwnerThread(waylandHost));
  auto* const runtime = controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime, nullptr);
  ASSERT_TRUE(runtime->BeginQuiesce());
  ASSERT_TRUE(runtime->IsQuiescent());
  ASSERT_TRUE(runtime->OutputPolicy());
  ASSERT_TRUE(runtime->RealizationKey());
  const auto& policy = *runtime->OutputPolicy();
  const auto& realization = *runtime->RealizationKey();
  const WaylandCandidateImageDescriptionIdentity identity{
      runtime->OwnerInstanceIdentity(), runtime->Generation(),
      {policy.authorityIdentity, policy.generation}, 81, 82, 83, 84, realization.surface,
      realization.drawable};
  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  parameters.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  parameters.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  parameters.range = KODI::VIDEO::OutputColorRange::FULL;
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(
      identity, parameters, *host.descriptionFactory);
  ASSERT_TRUE(owner);
  ASSERT_EQ(MakeLatestStagedPqDescriptionReady(host.descriptionBackend),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
  const auto completion = owner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(completion);
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
                  AttachCandidateImageDescription(*runtime, std::move(owner)));

  host.descriptionOwnerExecutor->deferTasks = true;
  EXPECT_FALSE(waylandHost.ProgressRetiredRuntimeResources(*runtime));
  auto pending = completion->GetSnapshot();
  EXPECT_TRUE(pending.retirementRequested);
  EXPECT_FALSE(pending.complete);
  EXPECT_FALSE(waylandHost.RetiredRuntimeResourcesTerminal(*runtime));
  ASSERT_EQ(host.descriptionOwnerExecutor->pending.size(), 1U);

  host.descriptionOwnerExecutor->DrainOne();
  ASSERT_TRUE(completion->GetSnapshot().complete);
  EXPECT_TRUE(waylandHost.ProgressRetiredRuntimeResources(*runtime));
  EXPECT_TRUE(waylandHost.RetiredRuntimeResourcesTerminal(*runtime));
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 1U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       WaylandHostPreservesClosedCandidateOwnerAdmissionResult)
{
  using namespace KODI::WINDOWING::WAYLAND;

  CWinSystemWaylandVulkan waylandHost;
  ASSERT_TRUE(KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess::
                  EstablishOwnerThread(waylandHost));
  auto* const runtime = controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime, nullptr);
  ASSERT_TRUE(runtime->BeginQuiesce());
  ASSERT_TRUE(runtime->IsQuiescent());
  ASSERT_TRUE(runtime->OutputPolicy());
  ASSERT_TRUE(runtime->RealizationKey());
  const auto& policy = *runtime->OutputPolicy();
  const auto& realization = *runtime->RealizationKey();
  const WaylandCandidateImageDescriptionIdentity identity{
      runtime->OwnerInstanceIdentity(), runtime->Generation(),
      {policy.authorityIdentity, policy.generation}, 81, 82, 83, 84, realization.surface,
      realization.drawable};
  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  parameters.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  parameters.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  parameters.range = KODI::VIDEO::OutputColorRange::FULL;
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(
      identity, parameters, *host.descriptionFactory);
  ASSERT_TRUE(owner);
  ASSERT_EQ(MakeLatestStagedPqDescriptionReady(host.descriptionBackend),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto completion = owner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(completion);
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
                  AttachCandidateImageDescription(*runtime, std::move(owner)));

  const auto enqueueCallsBeforeRetirement = host.descriptionOwnerExecutor->enqueueCalls;
  host.descriptionOwnerExecutor->nextEnqueueResult =
      WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED;
  EXPECT_EQ(waylandHost.ProgressRetiredRuntimeResourcesWithStatus(*runtime),
            VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED);
  EXPECT_EQ(waylandHost.ProgressRetiredRuntimeResourcesWithStatus(*runtime),
            VulkanRuntimeRetiredResourcesProgress::OWNER_ADMISSION_CLOSED);
  EXPECT_FALSE(waylandHost.RetiredRuntimeResourcesTerminal(*runtime));
  EXPECT_FALSE(completion->GetSnapshot().complete);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 0U);
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCallsBeforeRetirement + 1U);
  EXPECT_TRUE(host.descriptionOwnerExecutor->pending.empty());
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 0U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RetainedRuntimeWaitsForExactCandidateOwnerTaskBeforeDroppingBundle)
{
  using namespace KODI::WINDOWING::WAYLAND;

  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->OutputPolicy());
  ASSERT_TRUE(predecessor->RealizationKey());
  const auto& policy = *predecessor->OutputPolicy();
  const auto& realization = *predecessor->RealizationKey();
  const WaylandCandidateImageDescriptionIdentity identity{
      predecessor->OwnerInstanceIdentity(), predecessor->Generation(),
      {policy.authorityIdentity, policy.generation}, 81, 82, 83, 84, realization.surface,
      realization.drawable};
  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  parameters.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  parameters.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  parameters.range = KODI::VIDEO::OutputColorRange::FULL;
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(
      identity, parameters, *host.descriptionFactory);
  ASSERT_TRUE(owner);
  ASSERT_EQ(MakeLatestStagedPqDescriptionReady(host.descriptionBackend),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  ASSERT_EQ(owner->GetSnapshot().state, WaylandCandidateImageDescriptionState::READY);
  // Candidate description preparation has not attached to or committed the Wayland surface.
  ASSERT_EQ(host.descriptionBackend.facts.back()->setImageDescriptionCalls, 0U);
  ASSERT_EQ(host.descriptionBackend.facts.back()->surfaceCommitCalls, 0U);
  const auto completion = owner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(completion);
  std::weak_ptr<CWaylandCandidateImageDescriptionOwner> weakOwner = owner;
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
                  AttachCandidateImageDescription(*predecessor, std::move(owner)));

  host.descriptionOwnerExecutor->deferTasks = true;
  host.drawableGeneration = 2;
  ASSERT_TRUE(DrainUntilGeneration(2));
  ASSERT_NE(controller.CurrentExecutionRuntime(), predecessor);
  ASSERT_EQ(host.retired.size(), 0U);
  ASSERT_FALSE(weakOwner.expired());
  auto requested = completion->GetSnapshot();
  EXPECT_TRUE(requested.retirementRequested);
  EXPECT_FALSE(requested.complete);
  ASSERT_EQ(host.descriptionOwnerExecutor->pending.size(), 1U);

  const auto enqueueCountAfterRequest = host.descriptionOwnerExecutor->enqueueCalls;
  for (unsigned int i = 0; i < 4; ++i)
  {
    static_cast<void>(controller.Progress());
    EXPECT_FALSE(weakOwner.expired());
    EXPECT_EQ(host.retired.size(), 0U);
    EXPECT_EQ(host.descriptionOwnerExecutor->pending.size(), 1U);
    EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCountAfterRequest);
  }

  host.descriptionOwnerExecutor->DrainOne();
  auto completed = completion->GetSnapshot();
  ASSERT_TRUE(completed.complete);
  EXPECT_EQ(completed.completionCount, 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 1U);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_EQ(host.retired.size(), 1U);
  EXPECT_EQ(host.retired.front(), predecessor);
  EXPECT_TRUE(weakOwner.expired());
  // Dropping the now-terminal bundle must not submit a second owner-thread destruction task.
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCountAfterRequest);
  EXPECT_EQ(host.descriptionOwnerExecutor->pending.size(), 0U);
  EXPECT_EQ(completion->GetSnapshot().completionCount, 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 1U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ClosedOwnerAdmissionKeepsRetainedPredecessorOwned)
{
  using namespace KODI::WINDOWING::WAYLAND;

  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->OutputPolicy());
  ASSERT_TRUE(predecessor->RealizationKey());
  const auto& policy = *predecessor->OutputPolicy();
  const auto& realization = *predecessor->RealizationKey();
  const WaylandCandidateImageDescriptionIdentity identity{
      predecessor->OwnerInstanceIdentity(), predecessor->Generation(),
      {policy.authorityIdentity, policy.generation}, 81, 82, 83, 84, realization.surface,
      realization.drawable};
  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  parameters.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  parameters.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  parameters.range = KODI::VIDEO::OutputColorRange::FULL;
  auto owner = CWaylandCandidateImageDescriptionOwner::Prepare(
      identity, parameters, *host.descriptionFactory);
  ASSERT_TRUE(owner);
  ASSERT_EQ(MakeLatestStagedPqDescriptionReady(host.descriptionBackend),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto completion = owner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(completion);
  std::weak_ptr<CWaylandCandidateImageDescriptionOwner> weakOwner = owner;
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
                  AttachCandidateImageDescription(*predecessor, std::move(owner)));

  host.descriptionOwnerExecutor->deferTasks = true;
  const auto enqueueCallsBeforeRetirement = host.descriptionOwnerExecutor->enqueueCalls;
  host.descriptionOwnerExecutor->nextEnqueueResult =
      WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED;
  host.drawableGeneration = 2;

  VulkanRuntimeGenerationProgress progress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int i = 0; i < 96 &&
                          progress != VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED;
       ++i)
  {
    if (!host.states.empty())
    {
      auto& state = *host.states.back();
      state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    }
    progress = controller.Progress();
  }

  ASSERT_EQ(progress, VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED);
  auto* const successor = controller.CurrentExecutionRuntime();
  ASSERT_NE(successor, nullptr);
  EXPECT_NE(successor, predecessor);
  EXPECT_EQ(controller.AdmittedGeneration(), 2U);
  EXPECT_EQ(predecessor->CandidateImageDescription().get(), weakOwner.lock().get());
  EXPECT_FALSE(weakOwner.expired());
  EXPECT_TRUE(host.retired.empty());
  EXPECT_FALSE(controller.CurrentExecutionRuntime() == predecessor);
  EXPECT_FALSE(controller.CurrentExecutionRuntime()->CandidateImageDescription() ==
               predecessor->CandidateImageDescription());

  const auto closed = completion->GetSnapshot();
  EXPECT_TRUE(closed.retirementRequested);
  EXPECT_FALSE(closed.complete);
  EXPECT_EQ(closed.completionCount, 0U);
  EXPECT_EQ(closed.ownerTaskSubmission, WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCallsBeforeRetirement + 1U);
  EXPECT_TRUE(host.descriptionOwnerExecutor->pending.empty());
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 0U);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED);
  EXPECT_FALSE(weakOwner.expired());
  EXPECT_TRUE(host.retired.empty());
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCallsBeforeRetirement + 1U);
  EXPECT_FALSE(completion->GetSnapshot().complete);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 0U);
  // Only after proving the controller never retries closed admission, permit
  // fixture cleanup through the same exact physical owner.
  host.descriptionOwnerExecutor->nextEnqueueResult.reset();
  auto cleanupOwner = weakOwner.lock();
  ASSERT_TRUE(cleanupOwner);
  ASSERT_EQ(cleanupOwner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  while (!host.descriptionOwnerExecutor->pending.empty())
    host.descriptionOwnerExecutor->DrainOne();
  EXPECT_TRUE(cleanupOwner->GetPhysicalCompletionRecord()->GetSnapshot().complete);
  cleanupOwner.reset();
  FinishMockShutdown();
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       CompletedCandidateDescriptionFromAnotherRuntimeCannotSatisfyRetirement)
{
  using namespace KODI::WINDOWING::WAYLAND;

  auto* const runtime = controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime, nullptr);
  ASSERT_TRUE(runtime->OutputPolicy());
  ASSERT_TRUE(runtime->RealizationKey());
  const auto& policy = *runtime->OutputPolicy();
  const auto& realization = *runtime->RealizationKey();
  WaylandCandidateImageDescriptionIdentity staleIdentity{
      runtime->OwnerInstanceIdentity(), runtime->Generation() + 1,
      {policy.authorityIdentity, policy.generation}, 81, 82, 83, 84, realization.surface,
      realization.drawable};
  KODI::VIDEO::OutputImageDescriptionContract parameters;
  parameters.encoding = KODI::VIDEO::OutputSurfaceEncoding::PQ;
  parameters.primaries = KODI::VIDEO::OutputColorPrimaries::BT2020;
  parameters.transfer = KODI::VIDEO::OutputColorTransfer::PQ;
  parameters.range = KODI::VIDEO::OutputColorRange::FULL;
  auto staleOwner = CWaylandCandidateImageDescriptionOwner::Prepare(
      staleIdentity, parameters, *host.descriptionFactory);
  ASSERT_TRUE(staleOwner);
  ASSERT_EQ(MakeLatestStagedPqDescriptionReady(host.descriptionBackend),
            WaylandImageDescriptionCallbackResult::ACCEPTED);
  const auto staleCompletion = staleOwner->GetPhysicalCompletionRecord();
  ASSERT_TRUE(staleCompletion);
  ASSERT_EQ(staleOwner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  ASSERT_TRUE(staleCompletion->GetSnapshot().complete);
  ASSERT_TRUE(KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
                  AttachCandidateImageDescription(*runtime, std::move(staleOwner)));

  EXPECT_FALSE(runtime->IsCandidateImageDescriptionRetirementTerminal());
  EXPECT_EQ(runtime->ProgressCandidateImageDescriptionRetirement(),
            VulkanRuntimeCandidateImageDescriptionRetirementStatus::IDENTITY_MISMATCH);
  EXPECT_FALSE(runtime->CandidateImageDescription()->GetSnapshot().identity.runtimeGeneration ==
               runtime->Generation());
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       StagesPresentationBlockedSuccessorWithoutDisturbingActivePredecessor)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  const auto publicationPrepareCallsBefore = host.candidatePublicationPrepareCalls;
  auto* const predecessorFoundation = predecessor->FoundationDomain().get();
  auto* const predecessorSurface = predecessor->WaylandTarget()->SurfaceDomain().get();
  auto& predecessorState = *host.states.front();

  VulkanNativeOutputPolicyAuthority policy;
  ASSERT_TRUE(policy.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                          KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  auto successorRecipe = host.recipe;
  successorRecipe.outputPolicy = policy.Current();
  host.recipe = successorRecipe;
  host.allowActiveCandidatePreparation = true;
  host.candidatePublicationReadiness = CandidatePublicationReadiness::WAITING;
  // The bundle has pre-commit presentation contracts, while the production Wayland host adds
  // the completed-candidate-output gate. Model that host authority explicitly in this test.
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::BLOCKED;
  ASSERT_TRUE(controller.SetRecipe(successorRecipe));

  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);

  auto* const successor = host.lastBuiltCandidate;
  ASSERT_NE(successor, nullptr)
      << "builds=" << host.builtDrawableGenerations.size()
      << " builderStatus=" << static_cast<int>(host.lastBuilderStatus)
      << " outputStatus=" << static_cast<int>(host.lastOutputRealization.status)
      << " waylandStatus=" << static_cast<int>(host.lastOutputRealization.waylandTargetStatus)
      << " pqGraphStatus=" << static_cast<int>(host.lastOutputRealization.pqGraphStatus)
      << " pqPresentationStatus="
      << static_cast<int>(host.lastOutputRealization.pqPresentationGraphStatus)
      << " activePreparationChecks=" << host.activeCandidatePreparationChecks
      << " controllerState=" << static_cast<int>(controller.CurrentState())
      << " activeRuntime=" << predecessor
      << " activeState=" << static_cast<int>(predecessor->State())
      << " desiredPolicyGeneration=" << host.recipe.outputPolicy.generation;
  ASSERT_NE(successor, predecessor);
  EXPECT_EQ(controller.StagedExecutionRuntime(), successor);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(successor->State(), VulkanRuntimeState::PREPARING);
  EXPECT_TRUE(successor->IsInternallyPrepared());
  EXPECT_TRUE(successor->IsPreparedWithoutPresentation());
  EXPECT_EQ(successor->PresentationEligibility(),
            VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_EQ(host.PresentationEligibility(*successor),
            VulkanRuntimePresentationEligibility::BLOCKED);
  EXPECT_NE(successor->PqOutputGraph(), nullptr);
  EXPECT_NE(successor->PqPresentationGraph(), nullptr);
  EXPECT_EQ(successor->OutputGraph(), nullptr);
  EXPECT_EQ(successor->PresentationGraph(), nullptr);
  EXPECT_FALSE(successor->PresentationCommitEntered());
  ASSERT_NE(successor->CandidateImageDescription(), nullptr);
  const auto description = successor->CandidateImageDescription()->GetSnapshot();
  EXPECT_EQ(description.state,
            KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionState::READY);
  EXPECT_EQ(description.identity.runtimeCandidate, successor->OwnerInstanceIdentity());
  EXPECT_EQ(description.identity.runtimeGeneration, successor->Generation());
  ASSERT_TRUE(successor->OutputPolicy());
  EXPECT_EQ(description.identity.outputPolicy,
            (KODI::VIDEO::OutputPolicyGenerationIdentity{
                successor->OutputPolicy()->authorityIdentity,
                successor->OutputPolicy()->generation}));
  EXPECT_EQ(description.identity.surface, successor->RealizationKey()->surface);
  EXPECT_EQ(description.identity.drawable.value, successor->RealizationKey()->drawable.value);
  ASSERT_NE(successor->WaylandTarget(), nullptr);
  EXPECT_FALSE(successor->WaylandTarget()->Target().IsReady());
  ASSERT_TRUE(successor->WaylandTarget()->PreparedPqPresentationRepresentation());
  const auto& representation =
      *successor->WaylandTarget()->PreparedPqPresentationRepresentation();
  EXPECT_TRUE(representation.IsValid());
  EXPECT_EQ(representation.format, VK_FORMAT_A2B10G10R10_UNORM_PACK32);
  EXPECT_EQ(representation.colorSpace, VK_COLOR_SPACE_PASS_THROUGH_EXT);
  EXPECT_EQ(representation.signal.signal, VulkanWaylandPresentationSignal::PQ);
  EXPECT_EQ(representation.signal.transfer, KODI::VIDEO::OutputColorTransfer::PQ);
  EXPECT_EQ(representation.signal.primaries, KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_EQ(successor->FoundationDomain().get(), predecessorFoundation);
  EXPECT_EQ(successor->WaylandTarget()->SurfaceDomain().get(), predecessorSurface);
  EXPECT_NE(successor->CompositionGraph(), predecessor->CompositionGraph());
  ASSERT_TRUE(successor->CompositionGraph()->ObserveLogicalPreparation());
  ASSERT_TRUE(predecessor->CompositionGraph()->ObserveLogicalPreparation());
  EXPECT_NE(&successor->PqOutputGraph()->Targets(), &predecessor->OutputGraph()->Targets());
  ASSERT_EQ(host.states.size(), 2U);
  EXPECT_EQ(host.states.back()->pqOutputDrawCalls, 0U);
  EXPECT_EQ(host.states.back()->outputDrawCalls, 0U);
  EXPECT_EQ(host.states.back()->copyImageCalls, 0U);
  EXPECT_EQ(host.states.back()->acquisitions, 0U);
  EXPECT_EQ(host.states.back()->presents, 0U);
  EXPECT_EQ(host.states.back()->swapchainCreates, 0U);
  EXPECT_EQ(host.states.back()->lastTimelineSignalValue, 0U);
  ASSERT_FALSE(host.descriptionBackend.facts.empty());
  EXPECT_EQ(host.descriptionBackend.facts.back()->setImageDescriptionCalls, 0U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->surfaceCommitCalls, 0U);
  EXPECT_EQ(predecessorState.swapchainCreates, 1U);

  EXPECT_EQ(host.candidatePublicationPrepareCalls, publicationPrepareCallsBefore);
  EXPECT_EQ(host.outputActivationCalls, 0U);
  EXPECT_EQ(host.hostActivationPrepareCalls, 1U); // Initial S1 only.
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(controller.IsActive());
  EXPECT_TRUE(controller.BeginRender());
  EXPECT_EQ(host.baseRenderCalls, 1U);

  // The test-host seam makes this exact staged candidate presentation-eligible. It must
  // be revalidated and have its candidate-local publication prepared before S1 can quiesce.
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::ELIGIBLE;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(host.candidatePublicationPrepareCalls, publicationPrepareCallsBefore + 1U);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(host.candidatePublicationPrepareCalls, publicationPrepareCallsBefore + 2U);
  host.candidatePublicationReadiness = CandidatePublicationReadiness::READY;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_EQ(host.candidatePublicationPrepareCalls, publicationPrepareCallsBefore + 3U);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(controller.StagedExecutionRuntime(), successor);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  const auto executionObservation =
      TEST::VulkanRuntimeGenerationControllerTestAccess::ExecutionAuthority(controller)
          ->ObserveExecution();
  EXPECT_TRUE(executionObservation.candidate.published);
  EXPECT_EQ(executionObservation.candidate.runtimeGeneration, successor->Generation());
  // This regression's candidate is GUI-only (no video graph), so publication is not itself
  // proof of video executability; it does prove the authority slot is not dropped at handoff.
  EXPECT_FALSE(executionObservation.candidate.executable);
  EXPECT_EQ(host.lastBuiltCandidate, successor);
  EXPECT_EQ(host.candidatePublicationPrepareCalls, publicationPrepareCallsBefore + 3U);
  EXPECT_EQ(host.hostActivationPrepareCalls, 1U);
  EXPECT_FALSE(successor->PresentationCommitEntered());
  EXPECT_EQ(host.states.back()->swapchainCreates, 0U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       CancelledCandidateWithExecutionLeaseRetiresOnControllerOwnerAfterLeaseDrain)
{
  VulkanNativeOutputPolicyAuthority policy;
  ASSERT_TRUE(policy.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                          KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  auto successorRecipe = host.recipe;
  successorRecipe.outputPolicy = policy.Current();
  host.recipe = successorRecipe;
  host.allowActiveCandidatePreparation = true;
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::BLOCKED;
  ASSERT_TRUE(controller.SetRecipe(successorRecipe));
  ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);

  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = controller.StagedExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_NE(candidate, nullptr);
  auto candidateWeak =
      KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
          StagedCandidate(controller);
  ASSERT_FALSE(candidateWeak.expired());

  auto executionAuthority =
      KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
          ExecutionAuthority(controller);
  ASSERT_NE(executionAuthority, nullptr);
  executionAuthority->PublishCandidate(
      KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
          StagedExecutionRecord(controller));
  KODI::VIDEO::VideoOutputColorState pqOutput;
  pqOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  pqOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  pqOutput.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  pqOutput.renderTarget.peakLuminanceNits = 1000.0F;
  pqOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(pqOutput));
  auto candidateLease = executionAuthority->AcquireForOutput(pqOutput);
  ASSERT_TRUE(candidateLease);
  EXPECT_EQ(candidateLease.Runtime(), candidate);
  EXPECT_EQ(candidateLease.SelectedRoute(),
            VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE);

  // Candidate publication fails while the predecessor is still presentation-active. The
  // candidate is revoked, but its already-issued renderer lease retains that exact runtime
  // owner until the qualified lease-drain boundary.
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::ELIGIBLE;
  host.candidatePublicationReadiness = CandidatePublicationReadiness::FAILED;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_FALSE(executionAuthority->AcquireForOutput(pqOutput));
  EXPECT_EQ(candidateLease.Runtime(), candidate);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(candidateLease.Runtime() == candidate);
  EXPECT_FALSE(candidateWeak.expired());
  EXPECT_TRUE(host.retired.empty());
  EXPECT_EQ(std::count(host.candidatePublicationCancelled.begin(),
                       host.candidatePublicationCancelled.end(), candidate),
            1);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_FALSE(candidateWeak.expired());
  EXPECT_TRUE(host.retired.empty());

  candidateLease = {};
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_TRUE(candidateWeak.expired());
  EXPECT_EQ(std::count(host.retired.begin(), host.retired.end(), candidate), 1);
  EXPECT_EQ(std::count(host.candidatePublicationCancelled.begin(),
                       host.candidatePublicationCancelled.end(), candidate),
            1);
}


// B1f: lifecycle transitions are not compositor capability transitions.
TEST(VulkanGamescopePresentedPredecessorPolicyTest,
     ExactPreparingSuccessorRetainsPresentedSurfaceThroughQuiescing)
{
  using KODI::WINDOWING::WAYLAND::GamescopePresentedPredecessorLifetime;
  using KODI::WINDOWING::WAYLAND::CanPublishGamescopePresentedPqPolicy;
  const GamescopePresentedPredecessorLifetime active{true, false, false, false, false};
  const GamescopePresentedPredecessorLifetime draining{false, true, false, false, true};
  const GamescopePresentedPredecessorLifetime quiescent{false, false, true, true, false};

  EXPECT_TRUE(CanPublishGamescopePresentedPqPolicy(true, true, active));
  EXPECT_TRUE(CanPublishGamescopePresentedPqPolicy(true, true, draining));
  EXPECT_TRUE(CanPublishGamescopePresentedPqPolicy(true, true, quiescent));
}

TEST(VulkanGamescopePresentedPredecessorPolicyTest,
     RejectsUnrelatedDrainOrUnprovedPresentedSurface)
{
  using KODI::WINDOWING::WAYLAND::GamescopePresentedPredecessorLifetime;
  using KODI::WINDOWING::WAYLAND::CanPublishGamescopePresentedPqPolicy;
  const GamescopePresentedPredecessorLifetime noSuccessor{false, true, false, false, false};
  const GamescopePresentedPredecessorLifetime notYetQuiescent{false, false, true, false, true};
  const GamescopePresentedPredecessorLifetime exactHandoff{false, true, false, false, true};

  EXPECT_FALSE(CanPublishGamescopePresentedPqPolicy(true, true, noSuccessor));
  EXPECT_FALSE(CanPublishGamescopePresentedPqPolicy(true, true, notYetQuiescent));
  EXPECT_FALSE(CanPublishGamescopePresentedPqPolicy(true, false, exactHandoff));
}

TEST(VulkanGamescopePresentedPredecessorPolicyTest,
     NativeCapabilityRevocationStillOverridesQuiescingLifetime)
{
  using KODI::WINDOWING::WAYLAND::GamescopePresentedPredecessorLifetime;
  using KODI::WINDOWING::WAYLAND::CanPublishGamescopePresentedPqPolicy;
  const GamescopePresentedPredecessorLifetime exactHandoff{false, true, false, false, true};

  // An invalid HDR report, changed output association, or competing colour
  // authority must cause ObserveGamescopeHdrOutput::CanQualify() to be false.
  EXPECT_FALSE(CanPublishGamescopePresentedPqPolicy(false, true, exactHandoff));
}

TEST(VulkanRuntimeExecutionAuthorityTest,
     RoutesOutputToExactStagedCandidateAndPreservesItsIdentityAtPromotion)
{
  NativeGraphRuntimeHost host;
  const auto sdrRecipe = TEST::GuiOnlyRecipe();
  host.recipe = sdrRecipe;
  auto snapshot = host.AcquireSnapshot();
  ASSERT_TRUE(snapshot);

  auto sdrBuild = host.BuildCandidate(sdrRecipe, *snapshot, nullptr);
  ASSERT_TRUE(sdrBuild.Succeeded()) << "builderStatus=" << static_cast<int>(sdrBuild.status);
  auto sdr = std::shared_ptr<VulkanRuntimeBundle>{std::move(sdrBuild.bundle)};
  ASSERT_NE(sdr, nullptr);

  VulkanNativeOutputPolicyAuthority pqPolicy;
  ASSERT_TRUE(pqPolicy.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                             KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  auto pqRecipe = sdrRecipe;
  pqRecipe.outputPolicy = pqPolicy.Current();
  host.recipe = pqRecipe;
  snapshot = host.AcquireSnapshot();
  ASSERT_TRUE(snapshot);
  auto pqBuild = host.BuildCandidate(pqRecipe, *snapshot, sdr.get());
  ASSERT_TRUE(pqBuild.Succeeded()) << "builderStatus=" << static_cast<int>(pqBuild.status)
                                  << " outputStatus="
                                  << static_cast<int>(pqBuild.outputRealization.status);
  auto pq = std::shared_ptr<VulkanRuntimeBundle>{std::move(pqBuild.bundle)};
  ASSERT_NE(pq, nullptr);
  ASSERT_TRUE(pq->OutputPolicy());
  ASSERT_EQ(pq->OutputPolicy()->encoding, KODI::VIDEO::OutputSurfaceEncoding::PQ);

  auto executionAuthority = std::make_shared<VulkanRuntimeExecutionAuthority>();
  sdr->SetExecutionAuthority(executionAuthority);
  pq->SetExecutionAuthority(executionAuthority);
  auto sdrRecord = executionAuthority->CreateRecord(sdr);
  auto pqRecord = executionAuthority->CreateRecord(pq);
  ASSERT_NE(sdrRecord, nullptr);
  ASSERT_NE(pqRecord, nullptr);
  executionAuthority->PublishActive(sdrRecord);
  executionAuthority->PublishCandidate(pqRecord);

  KODI::VIDEO::VideoOutputColorState sdrOutput;
  sdrOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  sdrOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  sdrOutput.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(sdrOutput));

  KODI::VIDEO::VideoOutputColorState pqOutput;
  pqOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  pqOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  pqOutput.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  pqOutput.renderTarget.peakLuminanceNits = 1000.0F;
  pqOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  ASSERT_TRUE(KODI::VIDEO::IsVideoColorOutputStateValid(pqOutput));

  const auto sdrRoutes = executionAuthority->ObserveExecutionForOutput(sdrOutput);
  EXPECT_TRUE(sdrRoutes.active.matchesRequestedOutput);
  EXPECT_FALSE(sdrRoutes.candidate.matchesRequestedOutput);
  const auto pqRoutes = executionAuthority->ObserveExecutionForOutput(pqOutput);
  EXPECT_FALSE(pqRoutes.active.matchesRequestedOutput);
  EXPECT_TRUE(pqRoutes.candidate.matchesRequestedOutput);

  auto activeLease = executionAuthority->AcquireForOutput(sdrOutput);
  ASSERT_TRUE(activeLease);
  EXPECT_EQ(activeLease.SelectedRoute(), VulkanRuntimeExecutionAuthority::Route::ACTIVE);
  EXPECT_EQ(activeLease.Runtime(), sdr.get());
  EXPECT_TRUE(executionAuthority->IsCurrent(activeLease, sdrOutput));

  auto candidateLease = executionAuthority->AcquireForOutput(pqOutput);
  ASSERT_TRUE(candidateLease);
  EXPECT_EQ(candidateLease.SelectedRoute(),
            VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE);
  EXPECT_EQ(candidateLease.Runtime(), pq.get());
  EXPECT_EQ(candidateLease.Identity()->OwnerIdentity(), pq->OwnerInstanceIdentity());
  EXPECT_EQ(candidateLease.RuntimeGeneration(), pq->Generation());
  EXPECT_EQ(candidateLease.Identity()->ExecutionContext(),
            pq->Foundation()->Device().ExecutionContext());
  EXPECT_TRUE(executionAuthority->IsCurrent(candidateLease, pqOutput));
  auto duplicatedCandidateLease = TEST::VulkanRuntimeExecutionAuthorityTestAccess::DuplicateLease(
      *executionAuthority, candidateLease);
  ASSERT_TRUE(duplicatedCandidateLease);
  EXPECT_EQ(duplicatedCandidateLease.Identity(), candidateLease.Identity());
  EXPECT_EQ(duplicatedCandidateLease.SelectedRoute(),
            VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE);

  EXPECT_EQ(executionAuthority->AcquireActive().Runtime(), sdr.get());
  EXPECT_FALSE(executionAuthority->HandoffActiveToCandidate(pqRecord, pqRecord));
  EXPECT_EQ(executionAuthority->AcquireActive().Runtime(), sdr.get());
  EXPECT_EQ(executionAuthority->AcquireCandidate().Runtime(), pq.get());
  auto conflictingRecord = executionAuthority->CreateRecord(pq);
  ASSERT_NE(conflictingRecord, nullptr);
  executionAuthority->PublishCandidate(conflictingRecord);
  EXPECT_FALSE(executionAuthority->IsCurrent(duplicatedCandidateLease, pqOutput));
  EXPECT_FALSE(TEST::VulkanRuntimeExecutionAuthorityTestAccess::DuplicateLease(
      *executionAuthority, duplicatedCandidateLease));
  EXPECT_FALSE(executionAuthority->HandoffActiveToCandidate(sdrRecord, pqRecord));
  EXPECT_EQ(executionAuthority->AcquireActive().Runtime(), sdr.get());
  executionAuthority->PublishCandidate(pqRecord);
  EXPECT_TRUE(executionAuthority->HandoffActiveToCandidate(sdrRecord, pqRecord));
  EXPECT_FALSE(executionAuthority->HandoffActiveToCandidate(sdrRecord, pqRecord));
  EXPECT_TRUE(executionAuthority->IsCurrent(candidateLease, pqOutput));
  EXPECT_TRUE(executionAuthority->IsCurrent(duplicatedCandidateLease, pqOutput));
  EXPECT_EQ(duplicatedCandidateLease.Runtime(), pq.get());
  EXPECT_EQ(duplicatedCandidateLease.SelectedRoute(),
            VulkanRuntimeExecutionAuthority::Route::STAGED_CANDIDATE);
  EXPECT_EQ(candidateLease.Runtime(), pq.get());
  EXPECT_EQ(executionAuthority->AcquireActive().Runtime(), pq.get());
  EXPECT_FALSE(executionAuthority->AcquireCandidate());
  EXPECT_FALSE(executionAuthority->AcquireForOutput(sdrOutput));
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RapidDesiredUpdatesDiscardStagedCandidateAndBuildOnlyLatestRecipe)
{
  const auto publicationPrepareCallsBefore = host.candidatePublicationPrepareCalls;
  VulkanNativeOutputPolicyAuthority policy;
  ASSERT_TRUE(policy.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                          KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  auto r2 = host.recipe;
  r2.outputPolicy = policy.Current();
  host.recipe = r2;
  host.allowActiveCandidatePreparation = true;
  // The bundle's eligibility is its pre-commit contract. The host keeps physical presentation
  // blocked until this candidate has completed PQ output and reaches the existing transaction.
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::BLOCKED;
  ASSERT_TRUE(controller.SetRecipe(r2));
  ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  auto* const stale = host.lastBuiltCandidate;
  ASSERT_NE(stale, nullptr)
      << "builds=" << host.builtDrawableGenerations.size()
      << " builderStatus=" << static_cast<int>(host.lastBuilderStatus)
      << " outputStatus=" << static_cast<int>(host.lastOutputRealization.status)
      << " waylandStatus=" << static_cast<int>(host.lastOutputRealization.waylandTargetStatus)
      << " pqGraphStatus=" << static_cast<int>(host.lastOutputRealization.pqGraphStatus)
      << " pqPresentationStatus="
      << static_cast<int>(host.lastOutputRealization.pqPresentationGraphStatus)
      << " activePreparationChecks=" << host.activeCandidatePreparationChecks
      << " controllerState=" << static_cast<int>(controller.CurrentState())
      << " activeRuntime=" << controller.CurrentExecutionRuntime()
      << " activeState=" << static_cast<int>(controller.CurrentExecutionRuntime()->State())
      << " desiredPolicyGeneration=" << host.recipe.outputPolicy.generation;
  const auto staleOwnerIdentity = stale->OwnerInstanceIdentity();
  auto& staleState = *host.states.back();
  ASSERT_EQ(host.builtEnvironmentIdentities.size(), 2U);
  EXPECT_EQ(stale->PresentationEligibility(), VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_EQ(host.PresentationEligibility(*stale), VulkanRuntimePresentationEligibility::BLOCKED);

  auto r3 = r2;
  r3.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = r3;
  ASSERT_TRUE(controller.SetRecipe(r3));
  EXPECT_TRUE(controller.IsActive());
  EXPECT_EQ(controller.CurrentExecutionRuntime(), host.attached.front());
  EXPECT_EQ(controller.StagedExecutionRuntime(), nullptr);
  EXPECT_EQ(stale->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_EQ(staleState.draw.imageDestroy, 0);
  EXPECT_EQ(host.candidatePublicationPrepareCalls, publicationPrepareCallsBefore);

  auto r4 = r2;
  r4.outputEnvironment = TEST::OutputEnvironment(1, 3, 300.0F);
  host.recipe = r4;
  ASSERT_TRUE(controller.SetRecipe(r4));
  // Owner-thread Progress is the qualified retirement event: after it drives the revoked
  // candidate through quiescence and retired-resource completion, destruction must be observed.
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{staleState};
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  }
  EXPECT_GT(staleState.draw.imageDestroy, 0);
  EXPECT_TRUE(controller.IsActive());
  ASSERT_NE(host.lastBuiltCandidate, nullptr);
  EXPECT_NE(host.lastBuiltCandidate->OwnerInstanceIdentity(), staleOwnerIdentity);
  ASSERT_EQ(host.builtEnvironmentIdentities.size(), 3U);
  EXPECT_EQ(host.builtEnvironmentIdentities[1], r2.outputEnvironment.Identity());
  EXPECT_EQ(host.builtEnvironmentIdentities[2], r4.outputEnvironment.Identity());
  EXPECT_EQ(std::find(host.builtEnvironmentIdentities.begin(),
                      host.builtEnvironmentIdentities.end(), r3.outputEnvironment.Identity()),
            host.builtEnvironmentIdentities.end());
  EXPECT_EQ(host.candidatePublicationPrepareCalls, publicationPrepareCallsBefore);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       PqTargetPreparationFailureLeavesActiveRuntimeUsableAndDoesNotRetryContinuously)
{
  VulkanNativeOutputPolicyAuthority policy;
  ASSERT_TRUE(policy.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                          KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  auto successorRecipe = host.recipe;
  successorRecipe.outputPolicy = policy.Current();
  host.recipe = successorRecipe;
  host.allowActiveCandidatePreparation = true;
  host.failPqTargetPreparation = true;
  g_failOutputImageCreateCalls = 0;
  const auto publicationPrepareCallsBefore = host.candidatePublicationPrepareCalls;
  ASSERT_TRUE(controller.SetRecipe(successorRecipe));

  const auto buildCount = host.builtDrawableGenerations.size();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(g_failOutputImageCreateCalls, 1U);
  EXPECT_EQ(host.builtDrawableGenerations.size(), buildCount + 1U);
  EXPECT_TRUE(controller.IsActive());
  EXPECT_EQ(controller.CurrentExecutionRuntime(), host.attached.front());
  EXPECT_EQ(controller.CurrentExecutionRuntime()->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_TRUE(controller.BeginRender());
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(g_failOutputImageCreateCalls, 1U);
  EXPECT_EQ(host.builtDrawableGenerations.size(), buildCount + 1U);
  EXPECT_EQ(host.candidatePublicationPrepareCalls, publicationPrepareCallsBefore);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       IncompatibleExecutionDomainUsesExistingQuiesceFirstReplacementPath)
{
  VulkanNativeOutputPolicyAuthority policy;
  ASSERT_TRUE(policy.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                          KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  auto successorRecipe = host.recipe;
  successorRecipe.outputPolicy = policy.Current();
  successorRecipe.foundation.expectedIdentity =
      KODI::RENDERING::GraphicsPhysicalDeviceIdentity{999};
  host.recipe = successorRecipe;
  host.allowActiveCandidatePreparation = true;
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_TRUE(controller.SetRecipe(successorRecipe));

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1}));
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       DrawableChangeIsFreshnessFailureAndUsesQuiesceFirstPath)
{
  VulkanNativeOutputPolicyAuthority policy;
  ASSERT_TRUE(policy.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                          KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  auto successorRecipe = host.recipe;
  successorRecipe.outputPolicy = policy.Current();
  host.recipe = successorRecipe;
  host.allowActiveCandidatePreparation = true;
  auto* const predecessor = controller.CurrentExecutionRuntime();
  host.drawableGeneration = 2;
  ASSERT_TRUE(controller.SetRecipe(successorRecipe));

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1}));
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       PresentationEligibleSdrCandidateStagesOnlyBeforePredecessorQuiescence)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  auto successorRecipe = host.recipe;
  successorRecipe.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = successorRecipe;
  host.allowActiveCandidatePreparation = true;
  host.candidatePublicationReadiness = CandidatePublicationReadiness::WAITING;
  ASSERT_TRUE(controller.SetRecipe(successorRecipe));
  EXPECT_TRUE(controller.IsActive());
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);

  auto* const successor = host.lastBuiltCandidate;
  ASSERT_NE(successor, nullptr);
  EXPECT_TRUE(successor->IsPreparedWithoutPresentation());
  EXPECT_EQ(successor->PresentationEligibility(), VulkanRuntimePresentationEligibility::ELIGIBLE);
  EXPECT_FALSE(successor->PresentationCommitEntered());
  EXPECT_FALSE(successor->WaylandTarget()->Target().IsReady());
  ASSERT_EQ(host.states.size(), 2U);
  EXPECT_EQ(host.states.back()->swapchainCreates, 0U);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  host.candidatePublicationReadiness = CandidatePublicationReadiness::READY;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(controller.StagedExecutionRuntime(), successor);
  EXPECT_FALSE(successor->PresentationCommitEntered());
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 1}));
}

class FractionalScaleNativeGraphRuntimeHost final : public NativeGraphRuntimeHost
{
public:
  Actor::Protocol protocol{"VulkanWaylandRuntimeGenerationTest"};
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
    builtEnvironmentIdentities.push_back(candidateRecipe.outputEnvironment.Identity());
    builtTransitionCorrelations.push_back(candidateRecipe.outputTransitionCorrelation);
    states.emplace_back(std::make_unique<TEST::NativeGraphState>());
    auto& candidateState = *states.back();
    candidateState.surfaceExtent = snapshot.guiExtent;
    candidateState.draw.maxImageExtent =
        {snapshot.guiExtent.width, snapshot.guiExtent.height, 1};
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{candidateState};
    auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
        candidateRecipe, snapshot, TEST::GuiOnlyOutputResolver(), TEST::NativeApis(), predecessor);
    lastBuilderStatus = result.status;
    lastOutputRealization = result.outputRealization;
    lastBuiltCandidate = result.bundle.get();
    if (result.Succeeded() && result.bundle)
      runtimeNativeGraphStates.push_back({result.bundle.get(), &candidateState});
    return result;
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
  auto* initialRuntime = controller.CurrentExecutionRuntime();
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

  auto* replacement = controller.CurrentExecutionRuntime();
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
  const auto* const initialNativeState = host.NativeGraphStateFor(*initialRuntime);
  const auto* const replacementNativeState = host.NativeGraphStateFor(*replacement);
  ASSERT_NE(initialNativeState, nullptr);
  ASSERT_NE(replacementNativeState, nullptr);
  EXPECT_NE(initialNativeState, replacementNativeState);
  EXPECT_EQ(initialNativeState->instanceCreates, 1U);
  EXPECT_EQ(initialNativeState->deviceCreates, 1U);
  EXPECT_EQ(initialNativeState->surfaceCreates, 1U);
  ASSERT_EQ(initialNativeState->createdSwapchains.size(), 1U);
  ASSERT_EQ(initialNativeState->oldSwapchains.size(), 1U);
  EXPECT_EQ(initialNativeState->oldSwapchains[0], VK_NULL_HANDLE);
  EXPECT_EQ(replacementNativeState->instanceCreates, 0U);
  EXPECT_EQ(replacementNativeState->deviceCreates, 0U);
  EXPECT_EQ(replacementNativeState->surfaceCreates, 0U);
  ASSERT_EQ(replacementNativeState->createdSwapchains.size(), 1U);
  ASSERT_EQ(replacementNativeState->oldSwapchains.size(), 1U);
  EXPECT_EQ(replacementNativeState->oldSwapchains[0], initialSwapchain);
}

TEST_F(VulkanRuntimeGenerationControllerTest, InitialPublicationUsesRealBundleAndHidesCandidateUntilActive)
{
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(controller.IsActive());
  ASSERT_NE(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_EQ(controller.CurrentExecutionRuntime()->State(), VulkanRuntimeState::ACTIVE);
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
  ASSERT_TRUE(controller.CurrentExecutionRuntime()->OutputEnvironment());
  EXPECT_EQ(controller.CurrentExecutionRuntime()->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 1}));
  EXPECT_FLOAT_EQ(*controller.CurrentExecutionRuntime()->OutputEnvironment()->guiReferenceWhiteNits,
                  203.0F);
}

TEST_F(VulkanRuntimeGenerationControllerTest, NativeDisplayMutationDefersInitialPublication)
{
  host.nativeDisplayMutationInProgress = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_TRUE(host.builds.empty());
  EXPECT_FALSE(controller.HasPresentationTransitionInFlight());
  host.nativeDisplayMutationInProgress = false;
  PublishInitial();
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1}));
}

TEST_F(VulkanRuntimeGenerationControllerTest, NativeDisplayMutationDefersReplacementAndRevalidates)
{
  PublishInitial();
  auto* const predecessor = controller.CurrentExecutionRuntime();
  host.nativeDisplayMutationInProgress = true;
  EXPECT_TRUE(controller.BeginRender()); // exact old route remains available
  host.SetDrawableSnapshot(2);
  EXPECT_FALSE(controller.BeginRender()); // changed drawable is not admitted
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_FALSE(controller.HasPresentationTransitionInFlight());
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1}));
  host.SetDrawableSnapshot(3);
  host.nativeDisplayMutationInProgress = false;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_TRUE(controller.HasPresentationTransitionInFlight());
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 3}));
  EXPECT_FALSE(controller.HasPresentationTransitionInFlight());
}

TEST_F(VulkanRuntimeGenerationControllerTest, NativeDisplayMutationDefersSameDrawableEnvironmentReplacement)
{
  PublishInitial();
  auto* const predecessor = controller.CurrentExecutionRuntime();
  host.nativeDisplayMutationInProgress = true;
  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.current->outputEnvironmentIdentity = recipe.outputEnvironment.Identity();
  ASSERT_TRUE(controller.SetRecipe(recipe));
  EXPECT_FALSE(controller.BeginRender());
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1}));
  EXPECT_EQ(controller.AdmittedGeneration(), 1u);

  host.nativeDisplayMutationInProgress = false;
  for (unsigned int i = 0; i < 8 && controller.RuntimeInstanceGeneration() == 1; ++i)
    ASSERT_NE(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  ASSERT_EQ(controller.RuntimeInstanceGeneration(), 2u);
  EXPECT_EQ(controller.AdmittedGeneration(), 1u);
  ASSERT_NE(controller.CurrentExecutionRuntime(), nullptr);
  ASSERT_TRUE(controller.CurrentExecutionRuntime()->OutputEnvironment());
  EXPECT_EQ(controller.CurrentExecutionRuntime()->OutputEnvironment()->Identity(),
            recipe.outputEnvironment.Identity());
}

TEST_F(VulkanRuntimeGenerationControllerTest, NativeDisplayMutationDoesNotBlockFinalShutdown)
{
  PublishInitial();
  host.nativeDisplayMutationInProgress = true;
  controller.RequestShutdown();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1}));
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
}

TEST_F(VulkanRuntimeGenerationControllerTest, ShutdownWithdrawsOnlyCommittedExecutionAuthority)
{
  PublishInitial();
  const auto* const committed = controller.CurrentExecutionRuntime();
  ASSERT_NE(committed, nullptr);
  const auto committedOwner = committed->OwnerInstanceIdentity();
  const auto committedGeneration = committed->Generation();

  controller.RequestShutdown();
  ASSERT_EQ(host.runtimeExecutionWithdrawnCalls, 1U);
  ASSERT_TRUE(host.withdrawnExecutionRecord);
  EXPECT_EQ(host.withdrawnExecutionRecord->OwnerIdentity(), committedOwner);
  EXPECT_EQ(host.withdrawnExecutionRecord->RuntimeGeneration(), committedGeneration);

  controller.RequestShutdown();
  EXPECT_EQ(host.runtimeExecutionWithdrawnCalls, 1U);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       PendingOutputTransitionDefersLatestSuccessorWithoutQuiescingActiveRuntime)
{
  PublishInitial();
  auto* const active = controller.CurrentExecutionRuntime();
  ASSERT_NE(active, nullptr);
  ASSERT_TRUE(active->CanAcceptNewWork());
  host.allowActiveSuccessorPreparation = true;
  host.outputTransitionPending = true;

  auto firstSuccessor = host.builtRecipes.back();
  firstSuccessor.outputEnvironment = TEST::OutputEnvironment(1, 2, 240.0F);
  ASSERT_TRUE(controller.SetRecipe(firstSuccessor));
  const auto buildsBeforeWait = host.builds.size();

  for (unsigned int ownerPass = 0; ownerPass < 8; ++ownerPass)
  {
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
    EXPECT_EQ(controller.CurrentExecutionRuntime(), active);
    EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
    EXPECT_EQ(active->State(), VulkanRuntimeState::ACTIVE);
    EXPECT_TRUE(active->CanAcceptNewWork());
    EXPECT_TRUE(controller.CanBeginRender(controller.AdmittedGeneration()));
    EXPECT_EQ(host.builds.size(), buildsBeforeWait)
        << "unchanged coordinator authority must park, not repeatedly construct candidates";
  }

  auto newestSuccessor = firstSuccessor;
  newestSuccessor.outputEnvironment = TEST::OutputEnvironment(1, 3, 260.0F);
  ASSERT_TRUE(controller.SetRecipe(newestSuccessor));
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), active);
  EXPECT_EQ(host.builds.size(), buildsBeforeWait)
      << "the newer recipe supersedes the parked request without staging stale work";

  // The coordinator's existing progress identity changes when its pending transition reaches a
  // terminal/eligible state. The controller then retries the latest recipe once.
  host.outputTransitionPending = false;
  ++host.outputProgressRevision;
  static_cast<void>(controller.Progress());
  ASSERT_EQ(host.builds.size(), buildsBeforeWait + 1);
  EXPECT_EQ(host.builtRecipes.back().outputEnvironment.Identity(),
            newestSuccessor.outputEnvironment.Identity());

  controller.RequestShutdown();
  VulkanRuntimeGenerationProgress shutdown = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int ownerPass = 0; ownerPass < 16 &&
                                  shutdown != VulkanRuntimeGenerationProgress::SHUTDOWN;
       ++ownerPass)
    shutdown = controller.ProgressFinalShutdown();
  EXPECT_EQ(shutdown, VulkanRuntimeGenerationProgress::SHUTDOWN);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       NativeSdrCandidateBuildFailureRetainsPredecessorAndCoalescesRoutineSourceRefresh)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING;

  PublishInitial();
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->IsActive());
  host.allowActiveSuccessorPreparation = true;

  auto recipe = host.builtRecipes.back();
  recipe.outputEnvironment = TEST::OutputEnvironment(1, 2, 203.0F);
  recipe.runtimeOutputRequest = RuntimeOutputRequest{81, RuntimeOutputDomain::SDR,
                                                      RuntimeOutputParticipants::VIDEO_GUI};
  recipe.videoRequest = VideoPreparationVideoRequest();
  const auto snapshot = host.AcquireSnapshot();
  ASSERT_TRUE(snapshot);
  const auto range = recipe.outputEnvironment.range.value_or(OutputColorRange::FULL);
  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      range, OutputEncoding::SDR_BT709};
  const auto format = BuildPresentationTargetFormatAlphaRequirements(projection);
  ASSERT_TRUE(format);
  const auto target = BuildPresentationTargetIdentity(snapshot->surfaceIdentity,
                                                        snapshot->drawableGeneration,
                                                        projection, *format);
  ASSERT_TRUE(target);

  VulkanVideoOutputPreparationIntent intent;
  intent.sourceIdentity = {9, 1, 1};
  intent.intentGeneration = 17;
  intent.rendererLifecycleGeneration = 11;
  intent.rendererExecutionGeneration = 12;
  intent.rendererPolicyGeneration = 13;
  intent.displayPolicyGeneration = recipe.outputEnvironment.displayGeneration;
  intent.settingsPolicyGeneration = recipe.outputEnvironment.settingsGeneration;
  intent.outputPolicyAuthorityIdentity = recipe.outputPolicy.authorityIdentity;
  intent.outputPolicyGeneration = recipe.outputPolicy.generation;
  intent.presentationTargetGeneration = {2};
  intent.presentationTargetIdentity = *target;
  intent.desiredEncoding = OutputEncoding::SDR_BT709;
  intent.desiredMode = VideoOutputMode::SDR;
  intent.outputImageDescription = OutputImageDescriptionContract{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR, range,
      {}};
  intent.desiredOutputState.encoding = OutputEncoding::SDR_BT709;
  intent.desiredOutputState.mode = VideoOutputMode::SDR;
  intent.desiredOutputState.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  intent.desiredOutputState.outputSignal.decision = OutputStaticMetadataDecision::OMIT;
  ASSERT_TRUE(intent.IsValid());
  recipe.videoOutputPreparationIntent = intent;
  ASSERT_TRUE(controller.SetRecipe(recipe));

  host.failBuild = true;
  host.failedPreparationCancellationReady = false;
  const auto buildsBeforeFailure = host.builds.size();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds.size(), buildsBeforeFailure + 1)
      << "progress reason="
      << TEST::VulkanRuntimeGenerationControllerTestAccess::LastProgressFailureReason(controller);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_TRUE(predecessor->CanAcceptNewWork());
  EXPECT_TRUE(controller.CanBeginRender(controller.AdmittedGeneration()));
  EXPECT_EQ(host.failedPreparationCancellationCalls, 1U);
  ASSERT_TRUE(host.failedPreparationCancellationIntent);
  EXPECT_EQ(host.failedPreparationCancellationIntent->presentationTargetGeneration,
            intent.presentationTargetGeneration);
  EXPECT_EQ(host.failedPreparationCancellationIntent->presentationTargetIdentity,
            intent.presentationTargetIdentity);

  auto nextFrameRecipe = recipe;
  ++nextFrameRecipe.videoOutputPreparationIntent->sourceIdentity.sequence;
  ASSERT_TRUE(controller.SetRecipe(nextFrameRecipe));
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds.size(), buildsBeforeFailure + 1)
      << "a routine source identity refresh does not retry the same failed native-SDR output "
         "route once per frame";
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->CanAcceptNewWork());
  EXPECT_EQ(host.failedPreparationCancellationCalls, 2U)
      << "a deferred exact-target cancellation is rechecked without rebuilding";

  host.failedPreparationCancellationReady = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds.size(), buildsBeforeFailure + 1);
  EXPECT_EQ(host.failedPreparationCancellationCalls, 3U);
  EXPECT_EQ(host.failedPreparationCancellationIntent->presentationTargetIdentity, *target);

  // A newer application request is an explicit authority change and may retry the candidate.
  nextFrameRecipe.runtimeOutputRequest->generation++;
  ASSERT_TRUE(controller.SetRecipe(nextFrameRecipe));
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.builds.size(), buildsBeforeFailure + 2);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->CanAcceptNewWork());

  controller.RequestShutdown();
  VulkanRuntimeGenerationProgress shutdown = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int ownerPass = 0; ownerPass < 16 &&
                                  shutdown != VulkanRuntimeGenerationProgress::SHUTDOWN;
       ++ownerPass)
    shutdown = controller.ProgressFinalShutdown();
  EXPECT_EQ(shutdown, VulkanRuntimeGenerationProgress::SHUTDOWN)
      << "a parked preparation failure must not strand the predecessor at shutdown";
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       UnqualifiedSameRealizationSuccessorKeepsActivePredecessorAndAllowsShutdown)
{
  PublishInitial();
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_TRUE(predecessor->IsActive());

  auto unqualified = host.builtRecipes.back();
  unqualified.outputEnvironment = TEST::OutputEnvironment(1, 2, 230.0F);
  host.SetDrawableSnapshot(1);
  ASSERT_TRUE(controller.SetRecipe(unqualified));

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(predecessor->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_TRUE(predecessor->CanAcceptNewWork());
  EXPECT_TRUE(controller.CanBeginRender(controller.AdmittedGeneration()));
  EXPECT_EQ(host.builds.size(), 1U)
      << "an unavailable successor route must not quiesce the still-compatible predecessor";

  controller.RequestShutdown();
  VulkanRuntimeGenerationProgress shutdown = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int ownerPass = 0; ownerPass < 16 &&
                                  shutdown != VulkanRuntimeGenerationProgress::SHUTDOWN;
       ++ownerPass)
    shutdown = controller.ProgressFinalShutdown();
  EXPECT_EQ(shutdown, VulkanRuntimeGenerationProgress::SHUTDOWN);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       EnvironmentChangeReplacesCandidateWithoutChangingDrawable)
{
  PublishInitial();
  const auto originalEnvironment = *controller.CurrentExecutionRuntime()->OutputEnvironment();
  const auto originalRuntimeGeneration = controller.RuntimeInstanceGeneration();

  auto successorRecipe = TEST::GuiOnlyRecipe();
  successorRecipe.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.current->outputEnvironmentIdentity = successorRecipe.outputEnvironment.Identity();

  ASSERT_TRUE(controller.SetRecipe(successorRecipe));
  bool replaced = false;
  for (unsigned int i = 0; i < 8 && !replaced; ++i)
  {
    const auto progress = controller.Progress();
    ASSERT_NE(progress, VulkanRuntimeGenerationProgress::UNAVAILABLE);
    replaced = progress == VulkanRuntimeGenerationProgress::CURRENT;
  }
  ASSERT_TRUE(replaced);

  ASSERT_TRUE(controller.IsActive());
  const auto* successor = controller.CurrentExecutionRuntime();
  ASSERT_NE(successor, nullptr);
  ASSERT_TRUE(successor->OutputEnvironment());
  EXPECT_EQ(successor->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 2}));
  EXPECT_FLOAT_EQ(*successor->OutputEnvironment()->guiReferenceWhiteNits, 250.0F);
  EXPECT_EQ(successor->RealizationKey()->drawable.value, 1U);
  EXPECT_EQ(controller.AdmittedGeneration(), 1U);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), originalRuntimeGeneration + 1);
  EXPECT_EQ(originalEnvironment.Identity(), (KODI::VIDEO::OutputEnvironmentIdentity{1, 1}));
  EXPECT_FLOAT_EQ(*originalEnvironment.guiReferenceWhiteNits, 203.0F);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       PublishedEnvironmentChangeReplacesNoVideoRecipeOnSameDrawable)
{
  KODI::VIDEO::VideoColorPolicySnapshotOwner environmentAuthority;
  auto candidate = EnvironmentCandidate(203.0F);
  auto published = environmentAuthority.Publish(candidate);

  // Advance the real snapshot authority's independent identities to the specified
  // D4/E10 starting point without involving video or changing drawable facts.
  for (float white : {250.0F, 100.0F, 250.0F, 100.0F, 250.0F, 100.0F, 250.0F, 100.0F,
                      203.0F})
  {
    candidate = EnvironmentCandidate(white);
    published = environmentAuthority.Publish(candidate);
  }
  for (bool hdrEnabled : {true, false, true})
  {
    candidate = EnvironmentCandidate(203.0F);
    candidate.display.hdrOutputRouteEnabled = hdrEnabled;
    published = environmentAuthority.Publish(candidate);
  }
  ASSERT_EQ(published.outputEnvironment.Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{4, 10}));
  ASSERT_FLOAT_EQ(*published.outputEnvironment.guiReferenceWhiteNits, 203.0F);

  VulkanNativeOutputPolicyAuthority policyAuthority;
  ASSERT_TRUE(policyAuthority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                                    KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  ASSERT_TRUE(policyAuthority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::SDR,
                                                    KODI::VIDEO::OutputColorPrimaries::BT2020)
                  .Succeeded());
  ASSERT_TRUE(policyAuthority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::PQ,
                                                    KODI::VIDEO::OutputColorPrimaries::BT709)
                  .Succeeded());
  ASSERT_TRUE(policyAuthority.RequestSystemNeutral(KODI::VIDEO::OutputSurfaceEncoding::SDR,
                                                    KODI::VIDEO::OutputColorPrimaries::BT709)
                  .Succeeded());
  const auto policyP5 = policyAuthority.Current();
  ASSERT_EQ(policyP5.generation, 5U);

  auto recipe = TEST::GuiOnlyRecipe();
  recipe.outputPolicy = policyP5;
  recipe.outputEnvironment = published.outputEnvironment;
  ASSERT_FALSE(recipe.videoRequest.has_value());
  ASSERT_FALSE(recipe.outputTransitionCorrelation.has_value());
  host.current->outputEnvironmentIdentity = recipe.outputEnvironment.Identity();
  ASSERT_TRUE(controller.SetRecipe(recipe));
  PublishInitial();

  auto* const c1 = controller.CurrentExecutionRuntime();
  ASSERT_NE(c1, nullptr);
  const auto c1PhysicalKey = c1->RealizationKey();
  const auto c1RuntimeGeneration = controller.RuntimeInstanceGeneration();
  ASSERT_TRUE(c1PhysicalKey);
  const auto c1Environment = *c1->OutputEnvironment();
  EXPECT_EQ(c1Environment.Identity(), (KODI::VIDEO::OutputEnvironmentIdentity{4, 10}));
  EXPECT_FLOAT_EQ(*c1Environment.guiReferenceWhiteNits, 203.0F);
  EXPECT_EQ(c1Environment.guiReferenceWhiteStatus,
            KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE);
  EXPECT_EQ(c1Environment.guiReferenceWhiteProvenance,
            KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY);
  EXPECT_EQ(recipe.outputPolicy, policyP5);
  auto mutatedC1Environment = c1Environment;
  mutatedC1Environment.guiReferenceWhiteNits = 250.0F;
  EXPECT_FALSE(c1->SetOutputEnvironment(mutatedC1Environment));
  ASSERT_TRUE(c1->OutputEnvironment());
  EXPECT_FLOAT_EQ(*c1->OutputEnvironment()->guiReferenceWhiteNits, 203.0F);

  candidate = *environmentAuthority.GetPublished();
  candidate.outputEnvironment.guiReferenceWhiteNits = 250.0F;
  published = environmentAuthority.Publish(candidate);
  ASSERT_EQ(published.outputEnvironment.Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{4, 11}));
  ASSERT_FLOAT_EQ(*published.outputEnvironment.guiReferenceWhiteNits, 250.0F);

  // This is the exact immutable value copied by the owner-thread runtime refresh into
  // the persisted desired recipe; no picture, video request, correlation, or drawable
  // mutation participates in environment propagation.
  auto desiredRecipe = recipe;
  desiredRecipe.outputEnvironment = published.outputEnvironment;
  host.current->outputEnvironmentIdentity = desiredRecipe.outputEnvironment.Identity();
  ASSERT_TRUE(controller.SetRecipe(desiredRecipe));

  bool current = false;
  for (unsigned int i = 0; i < 8 && !current; ++i)
  {
    const auto progress = controller.Progress();
    ASSERT_NE(progress, VulkanRuntimeGenerationProgress::UNAVAILABLE);
    current = progress == VulkanRuntimeGenerationProgress::CURRENT;
  }
  ASSERT_TRUE(current);

  const auto* const c2 = controller.CurrentExecutionRuntime();
  ASSERT_NE(c2, nullptr);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), c1RuntimeGeneration + 1U);
  ASSERT_TRUE(c2->OutputEnvironment());
  EXPECT_EQ(*c2->RealizationKey(), *c1PhysicalKey);
  EXPECT_EQ(c2->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{4, 11}));
  EXPECT_FLOAT_EQ(*c2->OutputEnvironment()->guiReferenceWhiteNits, 250.0F);
  EXPECT_EQ(c2->OutputEnvironment()->guiReferenceWhiteStatus,
            KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE);
  EXPECT_EQ(c2->OutputEnvironment()->guiReferenceWhiteProvenance,
            KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY);
  ASSERT_GE(host.builtRecipes.size(), 2U);
  EXPECT_EQ(host.builtRecipes.back().outputPolicy, policyP5);
  EXPECT_EQ(host.builtRecipes.back().outputEnvironment.Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{4, 11}));
  EXPECT_FLOAT_EQ(*host.builtRecipes.back().outputEnvironment.guiReferenceWhiteNits, 250.0F);
  EXPECT_FALSE(host.builtRecipes.back().videoRequest.has_value());
  EXPECT_FALSE(host.builtRecipes.back().outputTransitionCorrelation.has_value());

  // The captured predecessor facts remain E10/203, and the working coordinate remains
  // fixed regardless of GUI reference white.
  EXPECT_EQ(c1Environment.Identity(), (KODI::VIDEO::OutputEnvironmentIdentity{4, 10}));
  EXPECT_FLOAT_EQ(*c1Environment.guiReferenceWhiteNits, 203.0F);
  EXPECT_FLOAT_EQ(KODI::VIDEO::HdrLinearWorkingScale::ToNits(1.0F), 203.0F);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       EnvironmentChangingDuringPreparedActivationRejectsStaleCandidate)
{
  PublishInitial();
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  const auto initialRuntimeGeneration = controller.RuntimeInstanceGeneration();
  host.candidatePublicationEvents.clear();
  host.publishedCandidateWasActive = false;
  auto successorRecipe = TEST::GuiOnlyRecipe();
  successorRecipe.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.current->outputEnvironmentIdentity = successorRecipe.outputEnvironment.Identity();
  host.candidatePublicationReadiness = CandidatePublicationReadiness::WAITING;
  ASSERT_TRUE(controller.SetRecipe(successorRecipe));
  for (unsigned int i = 0; i < 8 && host.candidatePublicationEvents.empty(); ++i)
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::PREPARING);
  ASSERT_EQ(host.candidatePublicationEvents, (std::vector<std::string>{"prepare"}));

  host.environmentChangeDuringHostActivation = KODI::VIDEO::OutputEnvironmentIdentity{1, 3};
  host.candidatePublicationReadiness = CandidatePublicationReadiness::READY;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_FALSE(host.publishedCandidateWasActive);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr); // Admission is closed while replacement realizes.
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), initialRuntimeGeneration);
  EXPECT_EQ(host.attached, (std::vector<VulkanRuntimeBundle*>{predecessor}));
  EXPECT_TRUE(host.retired.empty());

  successorRecipe.outputEnvironment = TEST::OutputEnvironment(1, 3, 300.0F);
  ASSERT_TRUE(controller.SetRecipe(successorRecipe));
  host.current->outputEnvironmentIdentity = successorRecipe.outputEnvironment.Identity();
  TEST::VulkanRuntimeGenerationControllerTestAccess::ClearLastProgressFailureReason(controller);
  const auto buildsBefore = host.builds.size();
  const auto replacementProgress = controller.Progress();
  EXPECT_EQ(replacementProgress, VulkanRuntimeGenerationProgress::CURRENT)
      << "buildsInPass=" << host.builds.size() - buildsBefore << ' '
      << DescribeReplacementWait(controller);
  ASSERT_TRUE(controller.IsActive());
  ASSERT_TRUE(controller.CurrentExecutionRuntime()->OutputEnvironment());
  EXPECT_EQ(controller.CurrentExecutionRuntime()->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 3}));
  EXPECT_FLOAT_EQ(*controller.CurrentExecutionRuntime()->OutputEnvironment()->guiReferenceWhiteNits,
                  300.0F);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       ProvisionalGeometryCanActivateBeforeNaturalFractionalScaleReplacement)
{
  host.current->geometry = {{3840, 2160}, {3840, 2160}, {3840, 2160}, 1.0,
                            KODI::WINDOWING::PresentationGeneration{1},
                            KODI::WINDOWING::PresentationDrawableGeneration{1}};
  ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(controller.IsActive());
  ASSERT_NE(controller.CurrentExecutionRuntime(), nullptr);
  const auto provisionalKey = controller.CurrentExecutionRuntime()->RealizationKey();
  ASSERT_TRUE(provisionalKey);
  EXPECT_EQ(provisionalKey->presentation.value, 1U);
  EXPECT_EQ(provisionalKey->drawable.value, 1U);

  // Wayland's fractional-scale/configure update arrives after initial admission.
  // The next ordinary snapshot observation is sufficient to request replacement;
  // startup does not need a synchronous geometry-settlement roundtrip.
  auto fractional = Snapshot(2);
  fractional.outputEnvironmentIdentity = host.current->outputEnvironmentIdentity;
  fractional.geometry = {{2259, 1271}, {2259, 1271}, {3840, 2161}, 1.7,
                          KODI::WINDOWING::PresentationGeneration{2},
                          KODI::WINDOWING::PresentationDrawableGeneration{2}};
  host.current = fractional;

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::QUIESCING);
  // The next progression completes quiescence and immediately builds/publishes the exact latest
  // drawable successor; no third external event is needed.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);

  ASSERT_TRUE(controller.IsActive());
  ASSERT_NE(controller.CurrentExecutionRuntime(), nullptr);
  const auto fractionalKey = controller.CurrentExecutionRuntime()->RealizationKey();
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
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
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
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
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
  host.SetDrawableSnapshot(2);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING); // Begin quiesce
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(host.attached.front()->State(), VulkanRuntimeState::QUIESCENT);
  // The same progression that observes quiescence builds and commits; predecessor retirement
  // is published only by that commit.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 2}));
  EXPECT_EQ(controller.AdmittedGeneration(), 2u);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 2u);
  ASSERT_EQ(host.attached.size(), 1u);
  ASSERT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(controller.CurrentExecutionRuntime()->Capabilities().vendor, "2");
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       ActivationWaitsForStaleStagedSuccessorRetirementBeforeHostCommit)
{
  PublishInitial();
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);

  const auto snapshot = host.AcquireSnapshot();
  ASSERT_TRUE(snapshot);
  ASSERT_FALSE(host.builtRecipes.empty());
  const auto replacementRecipe = host.builtRecipes.back();
  auto staleBuild = host.BuildCandidate(replacementRecipe, *snapshot, predecessor);
  ASSERT_TRUE(staleBuild.Succeeded());
  ASSERT_TRUE(staleBuild.bundle->BeginQuiesce());
  ASSERT_TRUE(staleBuild.bundle->IsLocallyQuiescent());
  auto staleCandidatePin = std::shared_ptr<VulkanRuntimeBundle>{std::move(staleBuild.bundle)};
  auto* const staleCandidate = staleCandidatePin.get();
  ASSERT_TRUE(TEST::VulkanRuntimeGenerationControllerTestAccess::InstallStaleStagedSuccessor(
      controller, staleCandidatePin));

  ASSERT_TRUE(TEST::VulkanRuntimeGenerationControllerTestAccess::PrepareCurrentRuntimeReplacement(
      controller));
  auto replacementBuild = host.BuildCandidate(replacementRecipe, *snapshot, predecessor);
  ASSERT_TRUE(replacementBuild.Succeeded());
  auto* const replacementCandidate = replacementBuild.bundle.get();
  ASSERT_TRUE(TEST::VulkanRuntimeGenerationControllerTestAccess::InstallActivationTransaction(
      controller, std::move(replacementBuild.bundle), snapshot->drawableGeneration.value));

  host.holdRetiredResources = true;
  host.calls.clear();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(TEST::VulkanRuntimeGenerationControllerTestAccess::HasActivationTransaction(
      controller));
  EXPECT_EQ(replacementCandidate->State(), VulkanRuntimeState::READY);
  EXPECT_EQ(
      TEST::VulkanRuntimeGenerationControllerTestAccess::StagedSuccessorCandidateIncludingStale(
          controller),
      staleCandidate);
  EXPECT_EQ(std::count(host.calls.begin(), host.calls.end(), "host_prepare"), 0);
  EXPECT_EQ(host.retired.size(), 0u);

  // The transaction candidate remains intact while the superseded staged owner drains. Only
  // after that exact owner reaches terminal retirement may host activation and commit proceed.
  host.holdRetiredResources = false;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(
      TEST::VulkanRuntimeGenerationControllerTestAccess::StagedSuccessorCandidateIncludingStale(
          controller),
      nullptr);
  EXPECT_NE(std::find(host.retired.begin(), host.retired.end(), staleCandidate),
            host.retired.end());
  EXPECT_EQ(std::count(host.calls.begin(), host.calls.end(), "host_prepare"), 1);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), replacementCandidate);
  EXPECT_TRUE(controller.IsActive());
}

TEST_F(VulkanRuntimeGenerationControllerTest, StaleGenerationClosesBeginRenderAdmissionBeforeBaseHook)
{
  PublishInitial();
  EXPECT_TRUE(controller.BeginRender());
  EXPECT_EQ(host.baseRenderCalls, 1u);
  host.SetDrawableSnapshot(2);
  EXPECT_FALSE(controller.BeginRender());
  EXPECT_FALSE(controller.CanBeginRender(1));
  EXPECT_FALSE(controller.CanBeginRender(2));
  EXPECT_EQ(host.baseRenderCalls, 1u);
}

TEST_F(VulkanRuntimeGenerationControllerTest, GenerationCoalescesWhileOldBundleDrains)
{
  PublishInitial();
  host.SetDrawableSnapshot(2);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  host.SetDrawableSnapshot(3);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.LatestRequestedGeneration(), 3u);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 3}));
}

TEST_F(VulkanRuntimeGenerationControllerTest, CandidateThatTurnsStaleIsDiscardedAndRetriedOnNextCall)
{
  PublishInitial();
  host.SetDrawableSnapshot(2);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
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
  host.SetDrawableSnapshot(2);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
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
  host.SetDrawableSnapshot(2);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  host.failBuild = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::UNAVAILABLE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_FALSE(controller.CanBeginRender(1));
}

TEST_F(VulkanRuntimeGenerationControllerTest, HostPreparationFailureDoesNotPublishCandidate)
{
  host.failAttach = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_NE(std::find(host.calls.begin(), host.calls.end(), "host_prepare"), host.calls.end());
  EXPECT_EQ(host.attached.size(), 0u);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::UNAVAILABLE);
}

TEST_F(VulkanRuntimeGenerationControllerTest, CandidateActivationPreparationFailureIsCancelled)
{
  host.failActivate = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_NE(std::find(host.calls.begin(), host.calls.end(), "host_prepare"), host.calls.end());
  EXPECT_EQ(host.attached.size(), 0u);
  EXPECT_EQ(host.candidatePublicationEvents,
            (std::vector<std::string>{"prepare", "cancel"}));
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 0u);
}

TEST_F(VulkanRuntimeGenerationControllerTest, ShutdownWhileQuiescingDrainsAndNeverBuildsReplacement)
{
  PublishInitial();
  host.SetDrawableSnapshot(2);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  controller.RequestShutdown();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1}));
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
}

TEST_F(VulkanRuntimeGenerationControllerTest, FinalShutdownUsesFastPathWhenNoOwnerWorkIsPending)
{
  PublishInitial();

  EXPECT_EQ(controller.ProgressFinalShutdown(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_EQ(host.finalOwnerWaitCalls, 0U);
  EXPECT_EQ(host.retired.size(), 1U);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       FinalShutdownWaitsForRetainedOwnerWorkBeforeRetiringAnyRuntime)
{
  PublishInitial();
  host.holdRetiredResources = true;
  host.SetDrawableSnapshot(2);
  bool successorPublished{false};
  for (unsigned int attempt = 0; attempt < 16; ++attempt)
  {
    const auto progress = controller.Progress();
    if (controller.IsActive() && controller.AdmittedGeneration() == 2)
    {
      successorPublished = true;
      break;
    }
    if (progress == VulkanRuntimeGenerationProgress::UNAVAILABLE ||
        progress == VulkanRuntimeGenerationProgress::SHUTDOWN)
      break;
  }
  ASSERT_TRUE(successorPublished);
  ASSERT_TRUE(host.retired.empty());
  ASSERT_EQ(host.retiredCapabilityIds.size(), 0U);

  // The predecessor remains owned while its exact owner-side retirement is pending. Final
  // shutdown must quiesce the active successor, wait for that completion signal, then retire
  // predecessor and successor in order without requesting a rendered frame.
  host.ownerTaskPending = true;
  EXPECT_EQ(controller.ProgressFinalShutdown(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(host.finalOwnerWaitCalls, 1U);
  EXPECT_EQ(host.retired.size(), 2U);
  EXPECT_EQ(host.retiredCapabilityIds, (std::vector<std::string>{"1", "2"}));
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       ShutdownReportsFailedRetainedPredecessorRetirementInsteadOfWaiting)
{
  PublishInitial();
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  host.holdRetiredResources = true;
  host.SetDrawableSnapshot(2);
  bool successorPublished{false};
  for (unsigned int attempt = 0; attempt < 16 && !successorPublished; ++attempt)
  {
    static_cast<void>(controller.Progress());
    successorPublished = controller.IsActive() && controller.AdmittedGeneration() == 2;
  }
  ASSERT_TRUE(successorPublished);
  ASSERT_EQ(TEST::VulkanRuntimeGenerationControllerTestAccess::RetainedPredecessorRuntime(
                controller),
            predecessor);

  // The predecessor's owner-side retirement fails (an invariant violation, such as a binding
  // that never entered RETIRING). Waiting cannot complete it, so shutdown must say so instead
  // of reporting WAITING on every pass.
  host.holdRetiredResources = false;
  host.failRetiredResourcesFor = predecessor;
  controller.RequestShutdown();
  auto progress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int attempt = 0;
       attempt < 16 && progress == VulkanRuntimeGenerationProgress::WAITING; ++attempt)
    progress = controller.Progress();
  EXPECT_EQ(progress, VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  // Fail-closed: the predecessor is still owned, and nothing was retired around it.
  EXPECT_EQ(TEST::VulkanRuntimeGenerationControllerTestAccess::RetainedPredecessorRuntime(
                controller),
            predecessor);
  EXPECT_TRUE(host.retired.empty());
}

TEST_F(VulkanRuntimeGenerationControllerTest, ShutdownDuringBuildDiscardsUnpublishedCandidate)
{
  host.shutdownDuringNextBuild = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_EQ(host.attached.size(), 0u);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       ShutdownAfterCommitBeginsWaitsForCoherentPublication)
{
  host.shutdownDuringNextHostCommit = true;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(controller.IsActive());
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(controller.CurrentExecutionRuntime()->State(), VulkanRuntimeState::ACTIVE);
  EXPECT_TRUE(host.publishedCandidateWasActive);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_EQ(host.retired.size(), 1u);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       FinalShutdownProgressesCurrentRuntimeExternalRetirementBeforeDetach)
{
  PublishInitial();
  auto* const exactRuntime = controller.CurrentExecutionRuntime();
  ASSERT_NE(exactRuntime, nullptr);
  host.holdRetiredResources = true;
  controller.RequestShutdown();

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_TRUE(host.retired.empty())
      << "runtime-local QUIESCE is not authority to detach an unresolved external owner";
  ASSERT_EQ(host.retiredResourceProgressOwners.size(), 1u);
  EXPECT_EQ(host.retiredResourceProgressOwners.front(), exactRuntime);

  // This models the authoritative external completion event; no rendered frame is required.
  host.holdRetiredResources = false;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  ASSERT_EQ(host.retiredResourceProgressOwners.size(), 2u);
  EXPECT_EQ(host.retiredResourceProgressOwners.back(), exactRuntime);
  ASSERT_EQ(host.calls.back(), "detach");
  EXPECT_LT(std::find(host.calls.begin(), host.calls.end(), "retired_resources_progress"),
            std::find(host.calls.begin(), host.calls.end(), "retire"));
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       FinalShutdownReobservesExactOwnerCompletionWhenQueueAlreadyIdle)
{
  PublishInitial();
  auto* const runtime = controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime, nullptr);
  host.holdRetiredResources = true;
  host.ownerTaskCompletesBeforeWait = true;

  EXPECT_EQ(controller.ProgressFinalShutdown(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(host.finalOwnerWaitCalls, 1U);
  EXPECT_EQ(host.retired.size(), 1U);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  ASSERT_GE(host.retiredResourceProgressOwners.size(), 2U);
  EXPECT_TRUE(std::all_of(host.retiredResourceProgressOwners.begin(),
                         host.retiredResourceProgressOwners.end(),
                         [runtime](const auto* owner) { return owner == runtime; }));
}

TEST_F(VulkanRuntimeGenerationControllerTest,
       FinalShutdownIdleQueueWithoutCompletionDoesNotRetireOrSpin)
{
  PublishInitial();
  auto* const runtime = controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime, nullptr);
  host.holdRetiredResources = true;

  EXPECT_EQ(controller.ProgressFinalShutdown(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_EQ(host.finalOwnerWaitCalls, 1U);
  EXPECT_TRUE(host.retired.empty());
  EXPECT_FALSE(host.RetiredRuntimeResourcesTerminal(*runtime));

  // The exact external owner may subsequently complete; the failed observation must not
  // fabricate completion or discard the runtime before then.
  host.holdRetiredResources = false;
  EXPECT_EQ(controller.ProgressFinalShutdown(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(host.retired.size(), 1U);
}

TEST_F(VulkanRuntimeGenerationControllerTest, TwoCompleteReplacementTransactionsAdvanceRuntimeIdentityTwice)
{
  PublishInitial();
  for (uint64_t generation : {2u, 3u})
  {
    host.SetDrawableSnapshot(generation);
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  }
  EXPECT_EQ(controller.AdmittedGeneration(), 3u);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 3u);
  EXPECT_EQ(host.builds, (std::vector<uint64_t>{1, 2, 3}));
  EXPECT_EQ(host.retired.size(), 2u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       CorrelationOnlyRecipeUpdateDoesNotReplacePhysicalRuntime)
{
  host.drawableGeneration = 2;
  ASSERT_TRUE(DrainUntilGeneration(2));
  host.drawableGeneration = 3;
  ASSERT_TRUE(DrainUntilGeneration(3));
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  ASSERT_EQ(controller.RuntimeInstanceGeneration(), 3U);
  auto executionAuthority =
      TEST::VulkanRuntimeGenerationControllerTestAccess::ExecutionAuthority(controller);
  ASSERT_NE(executionAuthority, nullptr);

  VulkanNativeOutputPolicyAuthority outputPolicyAuthority;
  const auto outputAcknowledgement = outputPolicyAuthority.RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding::SDR, KODI::VIDEO::OutputColorPrimaries::BT709);
  ASSERT_EQ(outputAcknowledgement.status,
            VulkanNativeOutputPolicyRequestStatus::UNCHANGED);
  auto active = executionAuthority->AcquireActive();
  ASSERT_TRUE(static_cast<bool>(active));
  ASSERT_EQ(active.Runtime(), predecessor);

  // The output acknowledgement selected the same SDR policy (physicalActivation=UNCHANGED).
  // Its new coordinator correlation must not force a replacement of the physical runtime.
  const KODI::VIDEO::OutputTransitionCorrelation correlation{{81}, 4};
  auto recipe = host.recipe;
  recipe.outputTransitionCorrelation = correlation;
  ASSERT_TRUE(controller.SetRecipe(recipe));
  const auto observation = executionAuthority->ObserveExecution();
  ASSERT_TRUE(observation.active.published || observation.candidate.published);
  EXPECT_TRUE(observation.active.published);
  EXPECT_EQ(observation.active.owner, predecessor->OwnerInstanceIdentity());
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_EQ(controller.StagedExecutionRuntime(), nullptr);
  EXPECT_TRUE(static_cast<bool>(active));
  EXPECT_EQ(active.Runtime(), predecessor);
  EXPECT_EQ(active.Identity()->OutstandingLeases(), 1U);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 3u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RecipeReplacementKeepsSuccessorExecutionRoutePublishedThroughHandoff)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  host.allowActiveCandidatePreparation = true;
  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::BLOCKED;
  auto replacement = host.recipe;
  replacement.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  auto candidatePin =
      TEST::VulkanRuntimeGenerationControllerTestAccess::StagedCandidate(controller).lock();
  auto* const candidate = candidatePin.get();
  ASSERT_NE(candidate, nullptr);

  auto authority = TEST::VulkanRuntimeGenerationControllerTestAccess::ExecutionAuthority(
      controller);
  ASSERT_NE(authority, nullptr);
  const auto candidateRecord =
      TEST::VulkanRuntimeGenerationControllerTestAccess::StagedExecutionRecord(controller);
  ASSERT_NE(candidateRecord, nullptr);
  authority->PublishCandidate(candidateRecord);

  // Model the first accepted SDR output ACK and the first in-flight frame lease. The physical
  // output policy is unchanged; the lease pins the exact active predecessor through recipe
  // publication and subsequent controller progression.
  auto firstFrameLease = authority->AcquireActive();
  ASSERT_TRUE(static_cast<bool>(firstFrameLease));
  ASSERT_EQ(firstFrameLease.Runtime(), predecessor);

  host.presentationEligibilityOverride = VulkanRuntimePresentationEligibility::ELIGIBLE;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  const auto duringHandoff = authority->ObserveExecution();
  EXPECT_TRUE(duringHandoff.active.published || duringHandoff.candidate.published);
  EXPECT_TRUE(duringHandoff.candidate.published);
  EXPECT_EQ(duringHandoff.candidate.owner, candidate->OwnerInstanceIdentity());
  EXPECT_EQ(firstFrameLease.Runtime(), predecessor);
  EXPECT_EQ(firstFrameLease.Identity()->OutstandingLeases(), 1U);

  firstFrameLease = {};
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  const auto afterCommit = authority->ObserveExecution();
  EXPECT_TRUE(afterCommit.active.published);
  EXPECT_EQ(afterCommit.active.owner, candidate->OwnerInstanceIdentity());
  EXPECT_FALSE(afterCommit.candidate.published);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), candidate);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       BusyOutputActivationGateRetainsCommittedPresentationTransaction)
{
  const auto predecessor = controller.CurrentExecutionRuntime();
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

  // Progress until the exact output gate reports BUSY. The controller may reach this boundary
  // in fewer calls than one per intermediate state; the transaction contract is the gate result,
  // not a fixed Progress() count.
  for (unsigned int i = 0; i < 16 && !host.busyReturned; ++i)
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_TRUE(host.busyReturned);
  ASSERT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);

  // BUSY is returned before the host/runtime callback, so no WSI swapchain commit has occurred.
  EXPECT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
  const auto* const committingCandidate = host.preparedCandidate;
  ASSERT_NE(committingCandidate, nullptr);
  EXPECT_FALSE(controller.CanCancelPreparingPresentationTarget(
      {committingCandidate->OutputPresentationTargetGeneration()},
      committingCandidate->OutputPresentationTargetIdentity()));
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 2}));
  EXPECT_EQ(host.outputActivationCalls, 1u);
  EXPECT_EQ(host.hostActivationCommits, initialHostActivationCommits);
  EXPECT_EQ(host.runtimePublishedCalls, initialRuntimePublishedCalls);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputActivationCommittedCalls);
  EXPECT_NE(host.preparedCandidate, nullptr);
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(host.attached.front(), predecessor);
  EXPECT_TRUE(host.retired.empty());
  ASSERT_EQ(host.states.size(), 2u);
  EXPECT_EQ(initialSwapchainCreates, 1u);
  EXPECT_EQ(host.states.back()->swapchainCreates, 0u);

  // Retrying the existing gate crosses the exact authorized WSI boundary once and publishes the
  // already prepared candidate without rebuilding it.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(host.outputActivationCalls, 2u);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 2}));
  EXPECT_EQ(host.states.back()->swapchainCreates, 1u);
  EXPECT_EQ(host.hostActivationCommits, initialHostActivationCommits + 1);
  EXPECT_EQ(host.runtimePublishedCalls, initialRuntimePublishedCalls + 1);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputActivationCommittedCalls + 1);
  ASSERT_NE(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_NE(controller.CurrentExecutionRuntime(), predecessor);
  ASSERT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(host.retired.front(), predecessor);
  EXPECT_EQ(controller.AdmittedGeneration(), 2u);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_TRUE(controller.CanCancelPreparingPresentationTarget(
      {controller.CurrentExecutionRuntime()->OutputPresentationTargetGeneration()},
      controller.CurrentExecutionRuntime()->OutputPresentationTargetIdentity()));
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       DeferredShutdownSurvivesBusyThenStaleAndRetiresCandidateBeforePredecessor)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  const auto initialHostCommits = host.hostActivationCommits;
  const auto initialPublications = host.runtimePublishedCalls;
  const auto initialOutputCommits = host.outputActivationCommittedCalls;

  auto replacementRecipe = host.recipe;
  replacementRecipe.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.recipe = replacementRecipe;
  host.drawableGeneration = 2;
  host.returnBusyOnce = true;
  host.returnStaleAfterBusy = true;
  ASSERT_TRUE(controller.SetRecipe(replacementRecipe));

  for (unsigned int i = 0; i < 16 && !host.busyReturned; ++i)
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_TRUE(host.busyReturned);
  ASSERT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
  auto* const failedCandidate = host.preparedCandidate;
  ASSERT_NE(failedCandidate, nullptr);
  auto* const failedCandidateState = host.NativeGraphStateFor(*failedCandidate);
  ASSERT_NE(failedCandidateState, nullptr);

  const auto progressWithRetiringOwnerBound = [&]() {
    const bool candidateAlreadyRetired =
        std::find(host.retired.begin(), host.retired.end(), failedCandidate) != host.retired.end();
    const auto* const callbackOwner = candidateAlreadyRetired ? predecessor : failedCandidate;
    auto* const callbackState = host.NativeGraphStateFor(*callbackOwner);
    if (!callbackState)
      return VulkanRuntimeGenerationProgress::UNAVAILABLE;
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{*callbackState};
    return controller.Progress();
  };

  controller.RequestShutdown();
  controller.RequestShutdown();
  EXPECT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
  EXPECT_EQ(host.hostActivationCommits, initialHostCommits);
  EXPECT_EQ(host.runtimePublishedCalls, initialPublications);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputCommits);

  EXPECT_EQ(progressWithRetiringOwnerBound(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  EXPECT_TRUE(host.staleReturned);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(host.staged, nullptr);
  ASSERT_EQ(host.attached.size(), 1U);
  EXPECT_EQ(host.attached.front(), predecessor);
  EXPECT_TRUE(host.retired.empty());
  EXPECT_EQ(host.hostActivationCommits, initialHostCommits);
  EXPECT_EQ(host.runtimePublishedCalls, initialPublications);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputCommits);

  // The stale gate was before WSI, so the candidate is canceled rather than classified as an
  // irreversible presentation failure. Shutdown progresses its retained candidate owner.
  controller.RequestShutdown();
  auto shutdownProgress = progressWithRetiringOwnerBound();
  for (unsigned int i = 0; i < 32 && shutdownProgress == VulkanRuntimeGenerationProgress::WAITING;
       ++i)
    shutdownProgress = progressWithRetiringOwnerBound();
  EXPECT_EQ(shutdownProgress, VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(host.hostActivationCancels, 1U);
  EXPECT_EQ(host.candidatePublicationCancelCalls, 1U);
  EXPECT_EQ(host.outputActivationCancellationCalls, 1U);
  EXPECT_EQ(host.outputDeferralFinishCalls, 1U);
  EXPECT_TRUE(host.attached.empty());
  EXPECT_EQ(host.retired,
            (std::vector<VulkanRuntimeBundle*>{failedCandidate, predecessor}));

  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  ASSERT_EQ(host.retired.size(), 2U);
  EXPECT_EQ(host.retired[0], failedCandidate);
  EXPECT_EQ(host.retired[1], predecessor);
  EXPECT_EQ(host.hostActivationCancels, 1U);
  EXPECT_EQ(host.candidatePublicationCancelCalls, 1U);
  EXPECT_EQ(host.outputActivationCancellationCalls, 1U);
  EXPECT_EQ(host.outputDeferralFinishCalls, 1U);
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(host.retired.size(), 2U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       FailedCandidateRetainsPresentationFoundationAndDescriptionUntilTerminal)
{
  using namespace KODI::WINDOWING::WAYLAND;

  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  auto replacementRecipe = host.recipe;
  replacementRecipe.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.recipe = replacementRecipe;
  host.drawableGeneration = 2;
  host.returnBusyOnce = true;
  host.returnStaleAfterBusy = true;
  host.prepareCandidateImageDescriptionForNextBuild = true;
  host.descriptionOwnerExecutor->deferTasks = true;
  ASSERT_TRUE(controller.SetRecipe(replacementRecipe));

  for (unsigned int i = 0; i < 16 && !host.busyReturned; ++i)
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_TRUE(host.busyReturned);
  ASSERT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
  auto* const failedCandidate = host.preparedCandidate;
  ASSERT_NE(failedCandidate, nullptr);
  ASSERT_NE(failedCandidate->WaylandTarget(), nullptr);
  EXPECT_FALSE(failedCandidate->WaylandTarget()->Target().IsReady());
  ASSERT_TRUE(failedCandidate->WaylandTarget()->Target().CanDestroy());
  ASSERT_NE(failedCandidate->CandidateImageDescription(), nullptr);
  ASSERT_NE(host.lastCandidateImageDescriptionCompletion, nullptr);
  ASSERT_EQ(host.states.size(), 2U);

  // Make an exact Foundation command-pool obligation outstanding after candidate preparation.
  // The candidate has not crossed the conductor-authorized WSI commit or acquired an image.
  auto& candidateState = *host.states.back();
  auto& predecessorState = *host.states.front();
  const auto predecessorSwapchainsBeforeCleanup = predecessorState.destroyedSwapchains;
  auto expectedPredecessorSwapchainDestruction = predecessorSwapchainsBeforeCleanup;
  for (const auto swapchain : predecessorState.createdSwapchains)
  {
    if (std::find(expectedPredecessorSwapchainDestruction.begin(),
                  expectedPredecessorSwapchainDestruction.end(), swapchain) ==
        expectedPredecessorSwapchainDestruction.end())
      expectedPredecessorSwapchainDestruction.emplace_back(swapchain);
  }
  const auto candidateSwapchainsBeforeCleanup = candidateState.destroyedSwapchains;
  const auto swapchainDestroyCount = [&candidateState] {
    return std::count(candidateState.shutdownEvents.begin(), candidateState.shutdownEvents.end(),
                      "swapchain");
  };
  const auto destroysBeforeFailedCleanup = swapchainDestroyCount();
  EXPECT_EQ(candidateState.swapchainCreates, 0U);
  candidateState.autoComplete = false;
  auto& foundation = *failedCandidate->Foundation();
  auto& commands = foundation.Commands();
  const auto executionContext = foundation.Device().ExecutionContext();
  VulkanCommandRecording recording;
  const auto pollCandidateCommands = [&]() {
    KODI::RENDERING::VULKAN::TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{
        candidateState};
    return commands.Poll(recording, executionContext);
  };
  ASSERT_EQ(commands.Begin(recording, executionContext), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(commands.End(recording, executionContext), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(commands.Submit(recording, executionContext, foundation.Completion(), token),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pollCandidateCommands(), VulkanCommandPollStatus::PENDING);

  controller.RequestShutdown();
  controller.RequestShutdown();
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::UNAVAILABLE);
  ASSERT_TRUE(host.staleReturned);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_FALSE(failedCandidate->IsQuiescent());
  EXPECT_EQ(host.attached, (std::vector<VulkanRuntimeBundle*>{predecessor}));
  EXPECT_TRUE(host.retired.empty());

  // Foundation completion is a separate prerequisite. Until it is observed, the canceled
  // candidate remains retained by the controller's retirement owner.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(failedCandidate->State(), VulkanRuntimeState::QUIESCING);
  EXPECT_FALSE(failedCandidate->IsQuiescent());
  EXPECT_FALSE(host.lastCandidateImageDescriptionCompletion->GetSnapshot().retirementRequested);
  EXPECT_EQ(swapchainDestroyCount(), destroysBeforeFailedCleanup);
  EXPECT_TRUE(host.retired.empty());

  // The candidate GUI graph also owns a submitted command from preparation. Complete through
  // the exact latest signal so both that command and the explicitly submitted token are covered;
  // completing only the lower token must leave Foundation quiescence blocked.
  ASSERT_GE(candidateState.lastTimelineSignalValue, token.timelineValue);
  candidateState.completedValue = candidateState.lastTimelineSignalValue;
  ASSERT_EQ(pollCandidateCommands(), VulkanCommandPollStatus::COMPLETE);
  for (unsigned int i = 0; i < 64 && !failedCandidate->IsQuiescent(); ++i)
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  const auto ownershipAfterCompletion = failedCandidate->ObserveOutstandingOwnership();
  EXPECT_EQ(failedCandidate->State(), VulkanRuntimeState::QUIESCENT)
      << "localQuiescent=" << failedCandidate->IsLocallyQuiescent()
      << " foundationQuiescent=" << failedCandidate->IsSharedFoundationQuiescent()
      << " commandPoolQuiescent=" << commands.IsQuiescent()
      << " commandFreeSlots=" << commands.FreeSlots()
      << " completed=" << candidateState.completedValue
      << " signaled=" << candidateState.lastTimelineSignalValue
      << " ownership(gui/composition/output/presentation/video)=" << ownershipAfterCompletion.gui
      << '/' << ownershipAfterCompletion.composition << '/' << ownershipAfterCompletion.output << '/'
      << ownershipAfterCompletion.presentation << '/' << ownershipAfterCompletion.video
      << " guiExecutor=" << static_cast<int>(failedCandidate->GuiGraph()->Frame().State())
      << " guiLeasePending="
      << failedCandidate->GuiGraph()->Frame().HasUnconsumedCompletedLease()
      << " guiContent=" << failedCandidate->GuiGraph()->Frame().HasDefinedContent()
      << " guiPoolOwnership=" << failedCandidate->GuiGraph()->Targets().HasOutstandingOwnership()
      << " coordinator=" << static_cast<int>(failedCandidate->FrameCoordinator()->State());
  EXPECT_TRUE(failedCandidate->IsQuiescent());
  auto completion = host.lastCandidateImageDescriptionCompletion->GetSnapshot();
  EXPECT_TRUE(completion.retirementRequested);
  EXPECT_FALSE(completion.complete);
  EXPECT_EQ(completion.cleanupState, WaylandImageDescriptionPhysicalCleanupState::SUBMISSION_REJECTED);
  EXPECT_EQ(completion.ownerTaskSubmission,
            WaylandImageDescriptionOwnerTaskEnqueueResult::OWNER_UNAVAILABLE);
  EXPECT_EQ(host.descriptionOwnerExecutor->pending.size(), 0U);
  EXPECT_TRUE(host.retired.empty());

  // Retry owner-task admission through the existing idempotent path, then prove neither physical
  // owner is released early while that Wayland task remains queued.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  completion = host.lastCandidateImageDescriptionCompletion->GetSnapshot();
  EXPECT_TRUE(completion.retirementRequested);
  EXPECT_FALSE(completion.complete);
  EXPECT_EQ(completion.cleanupState, WaylandImageDescriptionPhysicalCleanupState::QUEUED);
  ASSERT_EQ(host.descriptionOwnerExecutor->pending.size(), 1U);
  EXPECT_TRUE(host.retired.empty());
  EXPECT_TRUE(failedCandidate->WaylandTarget()->Target().CanDestroy());
  EXPECT_EQ(swapchainDestroyCount(), destroysBeforeFailedCleanup);

  const auto enqueueCount = host.descriptionOwnerExecutor->enqueueCalls;
  for (unsigned int i = 0; i < 3; ++i)
  {
    controller.RequestShutdown();
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
    EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
    EXPECT_FALSE(host.lastCandidateImageDescriptionOwner.expired());
    EXPECT_EQ(host.descriptionOwnerExecutor->pending.size(), 1U);
    EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCount);
    EXPECT_TRUE(host.retired.empty());
  }

  host.descriptionOwnerExecutor->DrainOne();
  completion = host.lastCandidateImageDescriptionCompletion->GetSnapshot();
  ASSERT_TRUE(completion.complete);
  EXPECT_EQ(completion.completionCount, 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 1U);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_TRUE(host.lastCandidateImageDescriptionOwner.expired());
  EXPECT_EQ(completion.completionCount, 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 1U);
  EXPECT_EQ(swapchainDestroyCount(), destroysBeforeFailedCleanup)
      << "the candidate created no swapchain and must not claim predecessor cleanup";
  EXPECT_EQ(candidateState.destroyedSwapchains, candidateSwapchainsBeforeCleanup);
  EXPECT_EQ(predecessorState.destroyedSwapchains, expectedPredecessorSwapchainDestruction)
      << "only the predecessor's exact swapchain resources are retired";
  EXPECT_TRUE(host.attached.empty());
  EXPECT_EQ(host.retired,
            (std::vector<VulkanRuntimeBundle*>{failedCandidate, predecessor}));
  EXPECT_EQ(host.baseRenderCalls, 0U);

  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(host.retired,
            (std::vector<VulkanRuntimeBundle*>{failedCandidate, predecessor}));
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCount);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ShutdownDuringIrreversiblePresentationFailureRetiresCandidateAndKeepsPredecessor)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  const auto initialHostCommits = host.hostActivationCommits;
  const auto initialPublications = host.runtimePublishedCalls;
  const auto initialOutputCommits = host.outputActivationCommittedCalls;
  auto replacementRecipe = host.recipe;
  replacementRecipe.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.recipe = replacementRecipe;
  host.drawableGeneration = 2;
  host.failNextSwapchainCreate = true;
  host.shutdownDuringNextSwapchainCreate = true;
  ASSERT_TRUE(controller.SetRecipe(replacementRecipe));

  auto activationProgress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int i = 0; i < 16 && !host.shutdownRequestedFromSwapchainCreate; ++i)
    activationProgress = controller.Progress();
  ASSERT_TRUE(host.shutdownRequestedFromSwapchainCreate);
  EXPECT_EQ(activationProgress, VulkanRuntimeGenerationProgress::UNAVAILABLE);

  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::IRREVERSIBLE_FAILED);
  ASSERT_EQ(host.states.size(), 2U);
  EXPECT_EQ(host.states.back()->swapchainCreates, 1U);
  EXPECT_EQ(host.states.back()->swapchainCreateResult, VK_ERROR_INITIALIZATION_FAILED);
  ASSERT_NE(host.staged, nullptr);
  EXPECT_EQ(host.staged, host.preparedCandidate);
  ASSERT_EQ(host.attached.size(), 1U);
  EXPECT_EQ(host.attached.front(), predecessor);
  EXPECT_TRUE(host.retired.empty());
  EXPECT_EQ(host.hostActivationCommits, initialHostCommits);
  EXPECT_EQ(host.runtimePublishedCalls, initialPublications);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputCommits);

  // The failed candidate remains transaction-owned through one retirement progression. The
  // still-attached predecessor is retired only by the subsequent shutdown progression.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(host.staged, nullptr);
  EXPECT_EQ(host.hostActivationCancels, 1U);
  EXPECT_EQ(host.candidatePublicationCancelCalls, 1U);
  EXPECT_EQ(host.outputActivationCancellationCalls, 1U);
  EXPECT_EQ(host.outputDeferralFinishCalls, 1U);
  ASSERT_EQ(host.attached.size(), 1U);
  EXPECT_EQ(host.attached.front(), predecessor);
  EXPECT_TRUE(host.retired.empty());

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  ASSERT_EQ(host.retired.size(), 1U);
  EXPECT_EQ(host.retired.front(), predecessor);
  EXPECT_EQ(host.hostActivationCancels, 1U);
  EXPECT_EQ(host.candidatePublicationCancelCalls, 1U);
  EXPECT_EQ(host.outputActivationCancellationCalls, 1U);
  EXPECT_EQ(host.outputDeferralFinishCalls, 1U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ShutdownDuringIrreversibleFailureRetainsPreparedDescriptionUntilOwnerTaskCompletes)
{
  using namespace KODI::WINDOWING::WAYLAND;

  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  auto replacementRecipe = host.recipe;
  replacementRecipe.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.recipe = replacementRecipe;
  host.drawableGeneration = 2;
  host.failNextSwapchainCreate = true;
  host.shutdownDuringNextSwapchainCreate = true;
  host.prepareCandidateImageDescriptionForNextBuild = true;
  host.descriptionOwnerExecutor->deferTasks = true;
  ASSERT_TRUE(controller.SetRecipe(replacementRecipe));

  auto activationProgress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int i = 0; i < 16 && !host.shutdownRequestedFromSwapchainCreate; ++i)
    activationProgress = controller.Progress();
  ASSERT_TRUE(host.shutdownRequestedFromSwapchainCreate);
  EXPECT_EQ(activationProgress, VulkanRuntimeGenerationProgress::UNAVAILABLE);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::IRREVERSIBLE_FAILED);

  auto* const failedCandidate = host.lastBuiltCandidate;
  ASSERT_NE(failedCandidate, nullptr);
  ASSERT_EQ(failedCandidate, host.preparedCandidate);
  ASSERT_NE(failedCandidate->CandidateImageDescription(), nullptr);
  ASSERT_NE(host.lastCandidateImageDescriptionCompletion, nullptr);
  ASSERT_FALSE(host.lastCandidateImageDescriptionOwner.expired());
  auto description = failedCandidate->CandidateImageDescription()->GetSnapshot();
  EXPECT_EQ(description.state, WaylandCandidateImageDescriptionState::READY);
  EXPECT_EQ(description.identity.runtimeCandidate, failedCandidate->OwnerInstanceIdentity());
  EXPECT_EQ(description.identity.runtimeGeneration, failedCandidate->Generation());
  ASSERT_TRUE(failedCandidate->OutputPolicy());
  EXPECT_EQ(description.identity.outputPolicy,
            (KODI::VIDEO::OutputPolicyGenerationIdentity{
                failedCandidate->OutputPolicy()->authorityIdentity,
                failedCandidate->OutputPolicy()->generation}));
  ASSERT_TRUE(failedCandidate->RealizationKey());
  EXPECT_EQ(description.identity.surface, failedCandidate->RealizationKey()->surface);
  EXPECT_EQ(description.identity.drawable, failedCandidate->RealizationKey()->drawable);

  // Preparation produced a real owner resource, but this failed candidate never attached its
  // image description to the surface or committed the surface.
  ASSERT_FALSE(host.descriptionBackend.facts.empty());
  EXPECT_EQ(host.descriptionBackend.facts.back()->setImageDescriptionCalls, 0U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->surfaceCommitCalls, 0U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 0U);
  auto completion = host.lastCandidateImageDescriptionCompletion->GetSnapshot();
  EXPECT_FALSE(completion.retirementRequested);
  EXPECT_FALSE(completion.complete);

  const auto initialHostCancels = host.hostActivationCancels;
  const auto initialPublicationCancels = host.candidatePublicationCancelCalls;
  const auto initialOutputCancels = host.outputActivationCancellationCalls;
  const auto initialDeferralFinishes = host.outputDeferralFinishCalls;
  const auto enqueueCallsBeforeRetirement = host.descriptionOwnerExecutor->enqueueCalls;
  controller.RequestShutdown();
  controller.RequestShutdown();

  // The first owner-task admission is rejected. The exact candidate remains in the failed
  // transaction, and another controller progression retries through the owner's idempotent API.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::IRREVERSIBLE_FAILED);
  EXPECT_EQ(failedCandidate->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_TRUE(host.retired.empty());
  EXPECT_FALSE(host.lastCandidateImageDescriptionOwner.expired());
  completion = host.lastCandidateImageDescriptionCompletion->GetSnapshot();
  EXPECT_TRUE(completion.retirementRequested);
  EXPECT_FALSE(completion.complete);
  EXPECT_EQ(completion.cleanupState, WaylandImageDescriptionPhysicalCleanupState::SUBMISSION_REJECTED);
  EXPECT_TRUE(host.descriptionOwnerExecutor->pending.empty());
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCallsBeforeRetirement + 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 0U);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  completion = host.lastCandidateImageDescriptionCompletion->GetSnapshot();
  EXPECT_TRUE(completion.retirementRequested);
  EXPECT_FALSE(completion.complete);
  EXPECT_EQ(completion.cleanupState, WaylandImageDescriptionPhysicalCleanupState::QUEUED);
  ASSERT_EQ(host.descriptionOwnerExecutor->pending.size(), 1U);
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCallsBeforeRetirement + 2U);

  const auto enqueueCount = host.descriptionOwnerExecutor->enqueueCalls;
  for (unsigned int i = 0; i < 4; ++i)
  {
    controller.RequestShutdown();
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
    EXPECT_EQ(controller.ActivationPhase(),
              VulkanRuntimeGenerationController::ActivationTransactionPhase::IRREVERSIBLE_FAILED);
    EXPECT_TRUE(host.retired.empty());
    EXPECT_FALSE(host.lastCandidateImageDescriptionOwner.expired());
    EXPECT_EQ(host.descriptionOwnerExecutor->pending.size(), 1U);
    EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCount);
    EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 0U);
  }

  host.descriptionOwnerExecutor->DrainOne();
  completion = host.lastCandidateImageDescriptionCompletion->GetSnapshot();
  ASSERT_TRUE(completion.complete);
  EXPECT_EQ(completion.completionCount, 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->setImageDescriptionCalls, 0U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->surfaceCommitCalls, 0U);

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_TRUE(host.lastCandidateImageDescriptionOwner.expired());
  EXPECT_TRUE(host.descriptionOwnerExecutor->pending.empty());
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCount);
  EXPECT_EQ(completion.completionCount, 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 1U);
  EXPECT_EQ(host.hostActivationCancels, initialHostCancels + 1);
  EXPECT_EQ(host.candidatePublicationCancelCalls, initialPublicationCancels + 1);
  EXPECT_EQ(host.outputActivationCancellationCalls, initialOutputCancels + 1);
  EXPECT_EQ(host.outputDeferralFinishCalls, initialDeferralFinishes + 1);
  ASSERT_EQ(host.attached.size(), 1U);
  EXPECT_EQ(host.attached.front(), predecessor);
  EXPECT_TRUE(host.retired.empty());
  EXPECT_EQ(host.baseRenderCalls, 0U);

  // Shutdown continues with the predecessor only after the failed candidate transaction has
  // cleared. No BeginRender/ordinary frame is needed to reach this point.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  ASSERT_EQ(host.retired.size(), 1U);
  EXPECT_EQ(host.retired.front(), predecessor);
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCount);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 1U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ClosedOwnerAdmissionRemainsDistinctAndRetainsFailedCandidate)
{
  using namespace KODI::WINDOWING::WAYLAND;

  auto replacementRecipe = host.recipe;
  replacementRecipe.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.recipe = replacementRecipe;
  host.drawableGeneration = 2;
  host.failNextSwapchainCreate = true;
  host.shutdownDuringNextSwapchainCreate = true;
  host.prepareCandidateImageDescriptionForNextBuild = true;
  host.descriptionOwnerExecutor->deferTasks = true;
  ASSERT_TRUE(controller.SetRecipe(replacementRecipe));

  auto activationProgress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int i = 0; i < 16 && !host.shutdownRequestedFromSwapchainCreate; ++i)
    activationProgress = controller.Progress();
  ASSERT_TRUE(host.shutdownRequestedFromSwapchainCreate);
  EXPECT_EQ(activationProgress, VulkanRuntimeGenerationProgress::UNAVAILABLE);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::IRREVERSIBLE_FAILED);
  auto* const failedCandidate = host.lastBuiltCandidate;
  ASSERT_NE(failedCandidate, nullptr);
  ASSERT_NE(failedCandidate->CandidateImageDescription(), nullptr);
  ASSERT_NE(host.lastCandidateImageDescriptionCompletion, nullptr);
  ASSERT_FALSE(host.lastCandidateImageDescriptionOwner.expired());
  ASSERT_FALSE(failedCandidate->IsFailedCandidateTerminal());

  const auto enqueueCallsBeforeRetirement = host.descriptionOwnerExecutor->enqueueCalls;
  host.descriptionOwnerExecutor->nextEnqueueResult = WaylandImageDescriptionOwnerTaskEnqueueResult::
      ADMISSION_CLOSED;
  controller.RequestShutdown();

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED);
  EXPECT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::IRREVERSIBLE_FAILED);
  EXPECT_EQ(failedCandidate->ProgressCandidateImageDescriptionRetirement(),
            VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_ADMISSION_CLOSED);
  EXPECT_EQ(failedCandidate->ProgressFailedCandidateRetirement(),
            VulkanRuntimeCandidateImageDescriptionRetirementStatus::OWNER_ADMISSION_CLOSED);
  EXPECT_FALSE(failedCandidate->IsCandidateImageDescriptionRetirementTerminal());
  EXPECT_FALSE(failedCandidate->IsFailedCandidateTerminal());
  EXPECT_FALSE(host.lastCandidateImageDescriptionOwner.expired());
  EXPECT_TRUE(host.retired.empty());

  const auto completion = host.lastCandidateImageDescriptionCompletion->GetSnapshot();
  EXPECT_TRUE(completion.retirementRequested);
  EXPECT_FALSE(completion.complete);
  EXPECT_EQ(completion.completionCount, 0U);
  EXPECT_EQ(completion.cleanupState, WaylandImageDescriptionPhysicalCleanupState::SUBMISSION_REJECTED);
  EXPECT_EQ(completion.ownerTaskSubmission,
            WaylandImageDescriptionOwnerTaskEnqueueResult::ADMISSION_CLOSED);
  EXPECT_TRUE(host.descriptionOwnerExecutor->pending.empty());
  EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCallsBeforeRetirement + 1U);
  EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 0U);

  for (unsigned int i = 0; i < 3; ++i)
  {
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED);
    EXPECT_EQ(controller.ActivationPhase(),
              VulkanRuntimeGenerationController::ActivationTransactionPhase::IRREVERSIBLE_FAILED);
    EXPECT_FALSE(host.lastCandidateImageDescriptionOwner.expired());
    EXPECT_TRUE(host.retired.empty());
    EXPECT_TRUE(host.descriptionOwnerExecutor->pending.empty());
    EXPECT_EQ(host.descriptionOwnerExecutor->enqueueCalls, enqueueCallsBeforeRetirement + 1U);
    EXPECT_FALSE(host.lastCandidateImageDescriptionCompletion->GetSnapshot().complete);
    EXPECT_EQ(host.descriptionBackend.facts.back()->destroyCalls, 0U);
  }
  // Only after proving the controller never retries closed admission, permit
  // fixture cleanup through the same exact physical owner.
  host.descriptionOwnerExecutor->nextEnqueueResult.reset();
  auto cleanupOwner = host.lastCandidateImageDescriptionOwner.lock();
  ASSERT_TRUE(cleanupOwner);
  ASSERT_EQ(cleanupOwner->MarkStale(), WaylandImageDescriptionRetirementResult::ACCEPTED);
  while (!host.descriptionOwnerExecutor->pending.empty())
    host.descriptionOwnerExecutor->DrainOne();
  EXPECT_TRUE(cleanupOwner->GetPhysicalCompletionRecord()->GetSnapshot().complete);
  cleanupOwner.reset();
  FinishMockShutdown();
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       DeferredShutdownAfterBusySuccessPublishesCoherentlyThenRetiresBothRuntimes)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  const auto initialHostCommits = host.hostActivationCommits;
  const auto initialPublications = host.runtimePublishedCalls;
  const auto initialOutputCommits = host.outputActivationCommittedCalls;

  auto replacementRecipe = host.recipe;
  replacementRecipe.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.recipe = replacementRecipe;
  host.drawableGeneration = 2;
  host.returnBusyOnce = true;
  ASSERT_TRUE(controller.SetRecipe(replacementRecipe));

  for (unsigned int i = 0; i < 16 && !host.busyReturned; ++i)
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_TRUE(host.busyReturned);
  ASSERT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::REALIZING);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
  auto* const candidate = host.preparedCandidate;
  ASSERT_NE(candidate, nullptr);
  controller.RequestShutdown();

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), candidate);
  EXPECT_EQ(host.hostActivationCommits, initialHostCommits + 1U);
  EXPECT_EQ(host.runtimePublishedCalls, initialPublications + 1U);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputCommits + 1U);
  ASSERT_EQ(host.retired.size(), 1U);
  EXPECT_EQ(host.retired.front(), predecessor);
  ASSERT_TRUE(host.outputOwnerPublicationContractValid)
      << host.outputOwnerPublicationFailureReason;
  const auto* publishedOwnerBinding = host.FindOutputOwnerBinding(*candidate);
  ASSERT_NE(publishedOwnerBinding, nullptr);
  ASSERT_EQ(publishedOwnerBinding->lifecycle,
            NativeGraphRuntimeHost::TestOutputOwnerLifecycle::PUBLISHED);

  // Keep the candidate's independently published output-owner binding outstanding while the
  // shutdown owner drains runtime work. Shutdown must remain pending until that exact binding
  // reports its own completion; no GPU, WSI-release, or compositor-PRESENTED event is fabricated.
  host.holdNextOutputOwnerRetirement = true;
  VulkanRuntimeGenerationProgress progress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int i = 0; i < 16 && progress == VulkanRuntimeGenerationProgress::WAITING; ++i)
    progress = controller.Progress();
  ASSERT_EQ(progress, VulkanRuntimeGenerationProgress::WAITING);
  const auto* retiringOwnerBinding = host.FindOutputOwnerBinding(*candidate);
  ASSERT_NE(retiringOwnerBinding, nullptr);
  EXPECT_EQ(retiringOwnerBinding->lifecycle,
            NativeGraphRuntimeHost::TestOutputOwnerLifecycle::RETIRING);
  EXPECT_FALSE(retiringOwnerBinding->retirementCompletionDelivered);
  EXPECT_TRUE(host.CompleteExactOutputOwnerRetirement(*candidate));
  const auto shutdownOwnership = candidate->ObserveOutstandingOwnership();
  const auto candidateStateBeforeTerminalProgress = candidate->State();
  const bool candidateLocallyQuiescentBeforeTerminalProgress = candidate->IsLocallyQuiescent();
  const bool candidateDescriptionTerminalBeforeTerminalProgress =
      candidate->IsCandidateImageDescriptionRetirementTerminal();
  const bool candidateCommandsQuiescentBeforeTerminalProgress =
      candidate->Foundation()->Commands().IsQuiescent();
  const bool candidateOutputBindingsPublished = candidate->HasOutputOwnerBindingsPublished();
  const int candidateOutputOwnerLifecycle = static_cast<int>(
      host.FindOutputOwnerBinding(*candidate)->lifecycle);
  const auto candidateShutdownSnapshot = candidate->ShutdownProgressSnapshot();
  const auto ownerProgressCallsBeforeTerminalProgress = host.retiredResourceProgressCalls;
  progress = VulkanRuntimeGenerationProgress::WAITING;
  for (unsigned int i = 0; i < 16 && progress == VulkanRuntimeGenerationProgress::WAITING; ++i)
    progress = controller.Progress();
  EXPECT_EQ(progress, VulkanRuntimeGenerationProgress::SHUTDOWN)
      << "candidateState=" << static_cast<int>(candidateStateBeforeTerminalProgress)
      << " locallyQuiescent=" << candidateLocallyQuiescentBeforeTerminalProgress
      << " ownership(gui/composition/output/presentation/video)=" << shutdownOwnership.gui << '/'
      << shutdownOwnership.composition << '/' << shutdownOwnership.output << '/'
      << shutdownOwnership.presentation << '/' << shutdownOwnership.video
      << " commandsQuiescent=" << candidateCommandsQuiescentBeforeTerminalProgress
      << " descriptionTerminal=" << candidateDescriptionTerminalBeforeTerminalProgress
      << " outputBindingsPublished=" << candidateOutputBindingsPublished
      << " outputOwnerLifecycle=" << candidateOutputOwnerLifecycle
      << " ownerProgressCalls=" << ownerProgressCallsBeforeTerminalProgress
      << " shutdownSnapshot=" << ::testing::PrintToString(candidateShutdownSnapshot);
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::NO_RUNTIME);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  ASSERT_EQ(host.retired.size(), 2U);
  EXPECT_EQ(host.retired[0], predecessor);
  EXPECT_EQ(host.retired[1], candidate);
  EXPECT_EQ(host.hostActivationCommits, initialHostCommits + 1U);
  EXPECT_EQ(host.runtimePublishedCalls, initialPublications + 1U);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputCommits + 1U);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       CommittedBusyTransactionFinishesThenConvergesToLatestDesiredRecipe)
{
  const auto* original = controller.CurrentExecutionRuntime();
  ASSERT_NE(original, nullptr);
  const auto initialHostCommits = host.hostActivationCommits;
  const auto initialPublications = host.runtimePublishedCalls;
  const auto initialOutputCommits = host.outputActivationCommittedCalls;

  auto e2 = host.recipe;
  e2.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  e2.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.recipe = e2;
  host.returnBusyOnce = true;
  ASSERT_TRUE(controller.SetRecipe(e2));

  for (unsigned int i = 0; i < 16 && !host.busyReturned; ++i)
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_TRUE(host.busyReturned);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
  auto* const committedCandidate = host.preparedCandidate;
  ASSERT_NE(committedCandidate, nullptr);
  const auto committedCandidateOwner = committedCandidate->OwnerInstanceIdentity();
  const uint64_t committedCandidateGeneration = committedCandidate->Generation();
  const auto committedCandidateCorrelation = committedCandidate->OutputTransitionProvenance();
  ASSERT_TRUE(committedCandidateCorrelation);
  ASSERT_TRUE(committedCandidate->OutputEnvironment());
  EXPECT_EQ(committedCandidate->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 2}));
  EXPECT_EQ(committedCandidate->OutputTransitionProvenance(), e2.outputTransitionCorrelation);

  for (const auto [generation, white] :
       {std::pair{3u, 300.0F}, std::pair{4u, 400.0F}, std::pair{5u, 500.0F}})
  {
    auto latest = host.recipe;
    latest.outputEnvironment = TEST::OutputEnvironment(1, generation, white);
    // The committed transaction remains tied to E2's exact correlation while
    // only its desired environment advances.
    latest.outputTransitionCorrelation = e2.outputTransitionCorrelation;
    host.recipe = latest;
    ASSERT_TRUE(controller.SetRecipe(latest));
    EXPECT_EQ(controller.ActivationPhase(),
              VulkanRuntimeGenerationController::ActivationTransactionPhase::COMMITTING);
    EXPECT_EQ(host.preparedCandidate, committedCandidate);
    EXPECT_EQ(committedCandidate->OutputEnvironment()->Identity(),
              (KODI::VIDEO::OutputEnvironmentIdentity{1, 2}));
    EXPECT_EQ(committedCandidate->OutputTransitionProvenance(), e2.outputTransitionCorrelation);
  }

  // BUSY retries the original E2 output reservation. Once E2 commits it remains the active,
  // executable runtime even though the desired environment has advanced to E5.
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_TRUE(controller.IsActive());
  EXPECT_EQ(controller.CurrentState(), VulkanRuntimeGenerationState::State::ACTIVE);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), committedCandidate);
  auto executionAuthority =
      TEST::VulkanRuntimeGenerationControllerTestAccess::ExecutionAuthority(controller);
  ASSERT_NE(executionAuthority, nullptr);
  const auto postCommitExecution = executionAuthority->ObserveExecution();
  EXPECT_TRUE(postCommitExecution.active.published);
  EXPECT_EQ(postCommitExecution.active.owner, committedCandidate->OwnerInstanceIdentity());
  ASSERT_EQ(host.attached.back(), committedCandidate);
  EXPECT_EQ(committedCandidate->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 2}));
  EXPECT_EQ(committedCandidate->OutputTransitionProvenance(), e2.outputTransitionCorrelation);
  EXPECT_EQ(host.outputActivationCalls, 2u);
  EXPECT_EQ(host.outputActivationCorrelations,
            (std::vector<std::optional<KODI::VIDEO::OutputTransitionCorrelation>>{
                e2.outputTransitionCorrelation, e2.outputTransitionCorrelation}));
  EXPECT_EQ(host.hostActivationCommits, initialHostCommits + 1);
  EXPECT_EQ(host.runtimePublishedCalls, initialPublications + 1);
  EXPECT_EQ(host.outputActivationCommittedCalls, initialOutputCommits + 1);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 1}));

  // The ordinary ACTIVE successor path advances toward E5. No intermediate E3/E4 candidates
  // are built, and the drawable identity remains unchanged.
  bool convergedToE5 = false;
  for (unsigned int i = 0; i < 48 && !convergedToE5; ++i)
  {
    const auto progress = controller.Progress();
    ASSERT_NE(progress, VulkanRuntimeGenerationProgress::UNAVAILABLE);
    ASSERT_NE(progress, VulkanRuntimeGenerationProgress::SHUTDOWN);
    const auto* active = controller.CurrentExecutionRuntime();
    convergedToE5 = active && active->OutputEnvironment() &&
                     active->OutputEnvironment()->Identity() ==
                         (KODI::VIDEO::OutputEnvironmentIdentity{1, 5}) &&
                     active->OutputTransitionProvenance() == host.recipe.outputTransitionCorrelation;
  }
  ASSERT_TRUE(convergedToE5);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 1, 1}));
  EXPECT_EQ(host.builtEnvironmentIdentities,
            (std::vector<KODI::VIDEO::OutputEnvironmentIdentity>{{1, 1}, {1, 2}, {1, 5}}));
  EXPECT_EQ(host.builtTransitionCorrelations,
            (std::vector<std::optional<KODI::VIDEO::OutputTransitionCorrelation>>{
                std::nullopt, e2.outputTransitionCorrelation,
                host.recipe.outputTransitionCorrelation}));
  const auto* committedOwnerBinding = host.FindOutputOwnerBinding(
      committedCandidateOwner, committedCandidateGeneration, *committedCandidateCorrelation);
  EXPECT_NE(committedOwnerBinding, nullptr);
  EXPECT_EQ(std::count(host.retired.begin(), host.retired.end(), committedCandidate), 1)
      << "active=" << controller.IsActive()
      << " committedOwner=" << committedCandidateOwner.value
      << " committedGeneration=" << committedCandidateGeneration
      << " ownerLifecycle="
      << (committedOwnerBinding ? static_cast<int>(committedOwnerBinding->lifecycle) : -1)
      << " ownerProgressCalls=" << host.retiredResourceProgressCalls;
  EXPECT_EQ(host.retired.size(), 2u);
  EXPECT_TRUE(std::all_of(host.retiredAfterQuiescence.begin(),
                          host.retiredAfterQuiescence.end(), [](bool quiescent) {
                            return quiescent;
                          }));
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       PreCommitDesiredRecipeChangeRejectsThePreparedCandidate)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  const auto predecessorEnvironment = *predecessor->OutputEnvironment();
  host.publicationCandidate = nullptr;
  auto e2 = host.recipe;
  e2.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  e2.outputTransitionCorrelation = KODI::VIDEO::OutputTransitionCorrelation{{81}, 2};
  host.recipe = e2;
  host.candidatePublicationReadiness = CandidatePublicationReadiness::WAITING;
  ASSERT_TRUE(controller.SetRecipe(e2));

  for (unsigned int i = 0; i < 12 && !host.publicationCandidate; ++i)
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_NE(host.publicationCandidate, nullptr);
  ASSERT_EQ(controller.ActivationPhase(),
            VulkanRuntimeGenerationController::ActivationTransactionPhase::PREPARING);
  auto* const staleCandidate = host.publicationCandidate;
  EXPECT_EQ(staleCandidate->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 2}));

  auto e3 = e2;
  e3.outputEnvironment = TEST::OutputEnvironment(1, 3, 300.0F);
  // Only environment identity changes; the exact transition correlation is stable.
  e3.outputTransitionCorrelation = e2.outputTransitionCorrelation;
  host.recipe = e3;
  ASSERT_TRUE(controller.SetRecipe(e3));
  host.candidatePublicationReadiness = CandidatePublicationReadiness::READY;

  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  EXPECT_EQ(controller.ActivationPhase(), std::nullopt);
  EXPECT_FALSE(controller.IsActive());
  EXPECT_TRUE(std::find(host.attached.begin(), host.attached.end(), staleCandidate) ==
              host.attached.end());
  EXPECT_EQ(host.attached.front(), predecessor);
  EXPECT_TRUE(host.retired.empty());
  EXPECT_EQ(predecessorEnvironment.Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 1}));
  EXPECT_FLOAT_EQ(*predecessorEnvironment.guiReferenceWhiteNits, 203.0F);

  TEST::VulkanRuntimeGenerationControllerTestAccess::ClearLastProgressFailureReason(controller);
  const auto buildsBefore = host.builtEnvironmentIdentities.size();
  const auto replacementProgress = controller.Progress();
  EXPECT_EQ(replacementProgress, VulkanRuntimeGenerationProgress::CURRENT)
      << "buildsInPass=" << host.builtEnvironmentIdentities.size() - buildsBefore << ' '
      << "ownerBindings=" << host.outputOwnerBindings.size()
      << " canceledPublications=" << host.candidatePublicationCancelled.size()
      << " failedOwnerPublication=" << host.outputOwnerPublicationFailureReason << ' '
      << DescribeReplacementWait(controller);
  ASSERT_TRUE(controller.IsActive());
  ASSERT_NE(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_EQ(controller.CurrentExecutionRuntime()->OutputEnvironment()->Identity(),
            (KODI::VIDEO::OutputEnvironmentIdentity{1, 3}));
  EXPECT_EQ(controller.CurrentExecutionRuntime()->OutputTransitionProvenance(),
            e3.outputTransitionCorrelation);
  EXPECT_EQ(host.builtEnvironmentIdentities,
            (std::vector<KODI::VIDEO::OutputEnvironmentIdentity>{{1, 1}, {1, 2}, {1, 3}}));
}

// Present-fence support is a device/Foundation capability, so it must be enabled before the
// initial runtime is created and remains shared by each drawable-generation successor.
struct VulkanNativeGraphGenerationControllerPresentReleaseTest
  : VulkanNativeGraphGenerationControllerTest
{
  void SetUp() override
  {
    host.controller = &controller;
    host.enableSwapchainMaintenance1ForBuild = true;
    ASSERT_TRUE(controller.SetRecipe(host.recipe));
    ASSERT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
    ASSERT_TRUE(controller.IsActive());
    ASSERT_TRUE(controller.CurrentExecutionRuntime()->HasNativeGraph());
    ASSERT_TRUE(host.IsNativeGraphStateBoundTo(*controller.CurrentExecutionRuntime()));
    ASSERT_TRUE(controller.CurrentExecutionRuntime()->FoundationDomain()->Device()
                    .Capabilities().SwapchainPresentFenceEnabled());
  }
};

TEST(VulkanRetiringRuntimeWsiOwner,
     OwnerObserverServicesExactReleaseForRetiringRuntimeAfterExecutionReplacement)
{
  using namespace KODI::VIDEO;
  using KODI::RENDERING::VULKAN::TEST::NativeGraphState;
  using KODI::RENDERING::VULKAN::TEST::ScopedNativeGraphStateBinding;
  using WaylandTestAccess =
      KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  // Use the actual window-system owner callback and a normally progressed runtime controller.
  // The fake host supplies deterministic Vulkan entry points, but every WSI ownership record
  // below is created by Acquire -> accepted queue marker -> MarkSubmitted -> native Present.
  NativeGraphRuntimeHost host;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  auto& authority = system.GetPresentationTargetAuthority();
  host.presentationAuthority = &authority;
  host.enableSwapchainMaintenance1ForBuild = true;
  host.preservePredecessorPresentFenceStatusForTest = true;
  ASSERT_TRUE(WaylandTestAccess::EstablishOwnerThread(system));

  auto controller = std::make_unique<VulkanRuntimeGenerationController>(host);
  host.controller = controller.get();
  auto* const controllerRaw = controller.get();
  ASSERT_TRUE(controller->SetRecipe(host.recipe));
  ASSERT_EQ(controller->Progress(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(controller->IsActive());
  auto* const runtime1 = controller->CurrentExecutionRuntime();
  ASSERT_NE(runtime1, nullptr);
  ASSERT_TRUE(host.IsNativeGraphStateBoundTo(*runtime1));
  const auto target1 = TEST::PresentationIdentity({1}, {1});
  ASSERT_EQ(runtime1->OutputPresentationTargetIdentity(), target1);
  ASSERT_EQ(runtime1->OutputPresentationTargetGeneration(), 1U);

  // Publish the first target through the shared authority, then prepare the exact drawable-2
  // successor. The successor's identity is the same projection used by the native runtime builder.
  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, target1}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto targets = authority.Snapshot();
  ASSERT_TRUE(targets.preparing);
  ASSERT_EQ(targets.preparing->identity, target1);
  const auto target1Ticket = authority.PrepareActivation(
      {targets.preparing->generation, target1, PresentationTargetReadiness::READY,
       PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
      std::nullopt);
  ASSERT_TRUE(target1Ticket);
  ASSERT_EQ(authority.CommitActivation(*target1Ticket),
            PresentationTargetCoordinatorResult::ACCEPTED);

  const auto target2 = TEST::PresentationIdentity({1}, {2});
  ASSERT_EQ(authority.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, target2}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  targets = authority.Snapshot();
  ASSERT_TRUE(targets.active);
  ASSERT_TRUE(targets.preparing);
  ASSERT_EQ(targets.active->identity, target1);
  ASSERT_EQ(targets.preparing->identity, target2);
  ASSERT_EQ(targets.preparing->generation.value, 2U);

  // Queue two genuine present operations on the current physical owner. Both release fences
  // start unsignalled so this exact native ownership can legally survive successor quiescence.
  auto* const predecessorState = host.NativeGraphStateFor(*runtime1);
  ASSERT_NE(predecessorState, nullptr);
  const auto queuePresent = [](VulkanRuntimeBundle& runtime, NativeGraphState& state,
                               VkResult releaseStatus)
      -> std::optional<std::pair<VulkanWaylandAcquiredImage, VulkanWaylandPresentOperation>> {
    ScopedNativeGraphStateBinding binding{state};
    auto* const wayland = runtime.WaylandTarget();
    auto* const foundation = runtime.Foundation();
    if (!wayland || !foundation || !wayland->Target().IsReady() ||
        !wayland->Target().Lifecycle() || !wayland->Target().Swapchain())
      return std::nullopt;
    auto& target = wayland->Target();
    auto& lifecycle = *target.Lifecycle();
    auto& swapchain = *target.Swapchain();
    VulkanWaylandAcquiredImage acquired{};
    if (lifecycle.Acquire(swapchain, 0, 0, acquired) != VulkanWaylandFrameStatus::SUCCESS)
      return std::nullopt;
    VulkanCompletionToken copy{};
    if (foundation->Completion().IssueMarker(copy) != VulkanCompletionIssueStatus::SUCCESS)
      return std::nullopt;
    copy.presentationGeneration = swapchain.Generation();
    if (lifecycle.MarkSubmitted(acquired, copy) != VulkanWaylandFrameStatus::SUCCESS)
      return std::nullopt;
    state.nextPresentFenceStatus = releaseStatus;
    VulkanWaylandPresentOperation present{};
    if (lifecycle.Present(swapchain, foundation->Device().QueueAuthority(),
                          {foundation->Device().PresentFamily(), 0}, acquired, present) !=
        VulkanWaylandFrameStatus::SUCCESS)
      return std::nullopt;
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    if (lifecycle.CompleteSubmission(swapchain, acquired) != VulkanWaylandFrameStatus::SUCCESS)
      return std::nullopt;
    return std::pair{acquired, present};
  };

  ASSERT_TRUE(runtime1->Foundation()->Device().Capabilities().SwapchainPresentFenceEnabled());
  const auto firstPresent = queuePresent(*runtime1, *predecessorState, VK_NOT_READY);
  ASSERT_TRUE(firstPresent);
  const auto unrelatedPresent = queuePresent(*runtime1, *predecessorState, VK_NOT_READY);
  ASSERT_TRUE(unrelatedPresent);
  const auto firstFence = predecessorState->presentFences.front().fence;
  const auto unrelatedFence = predecessorState->presentFences.back().fence;
  const auto queuedFenceStatus = [predecessorState](VkFence fence) -> std::optional<VkResult> {
    const auto found = std::find_if(
        predecessorState->presentFenceStatusByFence.rbegin(),
        predecessorState->presentFenceStatusByFence.rend(),
        [fence](const auto& entry) { return entry.first == fence; });
    return found == predecessorState->presentFenceStatusByFence.rend()
               ? std::nullopt
               : std::optional<VkResult>{found->second};
  };
  ASSERT_EQ(queuedFenceStatus(firstFence), VK_NOT_READY);
  ASSERT_EQ(queuedFenceStatus(unrelatedFence), VK_NOT_READY);
  ASSERT_NE(firstPresent->second.identity, unrelatedPresent->second.identity);
  ASSERT_TRUE(firstPresent->second.releaseFenceRequired);
  ASSERT_TRUE(unrelatedPresent->second.releaseFenceRequired);
  auto* const predecessorWayland = runtime1->WaylandTarget();
  ASSERT_NE(predecessorWayland, nullptr);
  auto& predecessorTarget = predecessorWayland->Target();
  ASSERT_TRUE(predecessorTarget.Lifecycle()->HasOnlyKnownQueuedPresentReleases());
  ASSERT_TRUE(predecessorTarget.Lifecycle()->HasOutstandingPresentationOwnership());
  ASSERT_EQ(predecessorTarget.Lifecycle()->State(firstPresent->first.index),
            VulkanWaylandImageState::PRESENT_QUEUED);
  ASSERT_EQ(predecessorTarget.Lifecycle()->State(unrelatedPresent->first.index),
            VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_EQ(predecessorTarget.Swapchain()->PollPresentRelease(firstPresent->second.identity),
            VulkanWaylandPresentReleaseStatus::PENDING);
  EXPECT_EQ(predecessorTarget.Swapchain()->PollPresentRelease(unrelatedPresent->second.identity),
            VulkanWaylandPresentReleaseStatus::PENDING);
  const auto predecessorOwner = runtime1->OwnerInstanceIdentity();
  const auto predecessorRuntimeGeneration = runtime1->Generation();
  const auto predecessorPtaGeneration = targets.active->generation;
  const auto predecessorPtaIdentity = targets.active->identity;
  ASSERT_EQ(predecessorPtaGeneration.value,
            runtime1->OutputPresentationTargetGeneration())
      << "PTA ACTIVE generation must be the exact predecessor runtime target generation";
  ASSERT_EQ(predecessorPtaIdentity, runtime1->OutputPresentationTargetIdentity());
  ASSERT_EQ(predecessorWayland->Target().Identity().presentationGeneration,
            predecessorPtaGeneration.value);
  ASSERT_EQ(predecessorWayland->Target().Identity().surface, predecessorPtaIdentity.surface);
  ASSERT_EQ(predecessorWayland->Target().Identity().drawable, predecessorPtaIdentity.drawable);
  host.activePresentationOwner = runtime1;
  host.activePresentationOwnerGeneration = predecessorPtaGeneration.value;
  host.activePresentationOwnerIdentity = predecessorPtaIdentity;

  host.drawableGeneration = 2;
  EXPECT_FALSE(controller->BeginRender());
  ASSERT_EQ(runtime1->State(), VulkanRuntimeState::QUIESCENT);
  const auto successorHandoff = runtime1->LocalQuiescenceCertificate();
  ASSERT_TRUE(successorHandoff);
  EXPECT_TRUE(successorHandoff->deferredNativePresentRelease)
      << "runtime=" << predecessorOwner.value << ':' << predecessorRuntimeGeneration
      << " target=" << predecessorPtaGeneration.value << '/' << predecessorPtaIdentity.drawable.value
      << " nativeGeneration=" << predecessorWayland->Target().Identity().presentationGeneration
      << " nativeDrawable=" << predecessorWayland->Target().Identity().drawable.value
      << " swapchain=" << predecessorWayland->Target().Swapchain()->Generation()
      << " presentationOwnership=" << successorHandoff->graphOwnership.presentation
      << " runtimeIdentity=" << runtime1->OutputPresentationTargetGeneration() << '/'
      << runtime1->OutputPresentationTargetIdentity().drawable.value;
  EXPECT_TRUE(successorHandoff->IsCompleteForSuccessorHandoff())
      << "deferredRelease=" << successorHandoff->deferredNativePresentRelease
      << " certificateComplete=" << successorHandoff->IsComplete();
  EXPECT_FALSE(successorHandoff->IsComplete())
      << "queued WSI release remains ownership even though GPU work is complete";

  bool runtime2Admitted = false;
  for (unsigned int i = 0; i < 96 && !runtime2Admitted; ++i)
  {
    predecessorState->completedValue =
        std::max(predecessorState->completedValue, predecessorState->lastTimelineSignalValue);
    runtime2Admitted = controller->BeginRender();
  }
  ASSERT_TRUE(runtime2Admitted);
  auto* const currentRuntime = controller->CurrentExecutionRuntime();
  ASSERT_NE(currentRuntime, nullptr);
  ASSERT_NE(currentRuntime, runtime1);
  ASSERT_EQ(controller->AdmittedGeneration(), 2U);
  ASSERT_TRUE(controller->IsActive());
  ASSERT_TRUE(host.IsNativeGraphStateBoundTo(*currentRuntime));
  auto* const currentState = host.NativeGraphStateFor(*currentRuntime);
  ASSERT_NE(currentState, nullptr);
  const auto currentContextFenceStatus = [currentState](VkFence fence) -> std::optional<VkResult> {
    const auto found = std::find_if(
        currentState->presentFenceStatusByFence.rbegin(),
        currentState->presentFenceStatusByFence.rend(),
        [fence](const auto& entry) { return entry.first == fence; });
    return found == currentState->presentFenceStatusByFence.rend()
               ? std::nullopt
               : std::optional<VkResult>{found->second};
  };
  EXPECT_EQ(currentContextFenceStatus(firstFence), VK_NOT_READY);
  for (const auto& [fence, status] : currentState->presentFenceStatusQueries)
  {
    if (fence == firstFence)
    {
      EXPECT_EQ(status, VK_NOT_READY) << "successor callback context queried exact predecessor fence";
    }
  }
  for (const auto& [fence, status] : predecessorState->presentFenceStatusQueries)
  {
    if (fence == firstFence)
    {
      EXPECT_EQ(status, VK_NOT_READY) << "predecessor callback context queried exact fence";
    }
  }
  EXPECT_EQ(runtime1->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_TRUE(predecessorTarget.Lifecycle()->HasOutstandingPresentationOwnership());
  EXPECT_TRUE(predecessorTarget.Lifecycle()->HasOwnerWsiObservationWork());
  EXPECT_EQ(predecessorTarget.Lifecycle()->State(firstPresent->first.index),
            VulkanWaylandImageState::PRESENT_QUEUED);
  ASSERT_EQ(currentRuntime->OutputPresentationTargetIdentity(), target2);
  ASSERT_EQ(currentRuntime->OutputPresentationTargetGeneration(),
            targets.preparing->generation.value);

  const auto target2Ticket = authority.PrepareActivation(
      {targets.preparing->generation, target2, PresentationTargetReadiness::READY,
       PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
      targets.active->generation);
  ASSERT_TRUE(target2Ticket);
  ASSERT_EQ(authority.CommitActivation(*target2Ticket),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto promotedTargets = authority.Snapshot();
  ASSERT_TRUE(promotedTargets.active);
  ASSERT_TRUE(promotedTargets.retiring);
  EXPECT_EQ(promotedTargets.active->identity, target2);
  EXPECT_EQ(promotedTargets.retiring->identity, predecessorPtaIdentity);
  EXPECT_EQ(promotedTargets.retiring->generation, predecessorPtaGeneration);
  ASSERT_TRUE(WaylandTestAccess::
                  AdoptRuntimeControllerForOwnerWsiTest(system, std::move(controller)));
  ASSERT_EQ(WaylandTestAccess::ResolveCommittedPresentationOwner(
                system, promotedTargets.retiring->generation,
                promotedTargets.retiring->identity),
            runtime1);
  ASSERT_EQ(WaylandTestAccess::ResolveCommittedPresentationOwner(
                system, promotedTargets.active->generation, promotedTargets.active->identity),
            currentRuntime);
  const auto executionAuthority =
      TEST::VulkanRuntimeGenerationControllerTestAccess::ExecutionAuthority(*controllerRaw);
  ASSERT_NE(executionAuthority, nullptr);
  {
    const auto execution = executionAuthority->AcquireActive();
    ASSERT_TRUE(static_cast<bool>(execution));
    ASSERT_EQ(execution.Runtime(), currentRuntime);
  }
  ASSERT_NE(predecessorOwner, currentRuntime->OwnerInstanceIdentity());
  EXPECT_EQ(predecessorRuntimeGeneration, runtime1->Generation());

  const auto oldAcquiresBefore = predecessorState->acquisitions;
  const auto oldPresentsBefore = predecessorState->presents;
  const auto oldReleasesBefore = predecessorState->releasedSwapchainImages;
  const auto oldFenceResetsBefore = predecessorState->presentFenceResets;

  // One different image's release becomes ready. The exact first release remains pending and
  // must continue to own its image after the application-owner observer visits both records.
  predecessorState->presentFenceStatusByFence.emplace_back(unrelatedFence, VK_SUCCESS);
  {
    ScopedNativeGraphStateBinding retiringOwnerBinding{*predecessorState};
    WaylandTestAccess::ObserveOwnerWsiFenceReadinessForTesting(system);
  }
  EXPECT_TRUE(predecessorTarget.Lifecycle()->HasOwnerWsiObservationWork());
  EXPECT_TRUE(predecessorTarget.Lifecycle()->HasOutstandingPresentationOwnership());
  EXPECT_EQ(predecessorTarget.Lifecycle()->State(firstPresent->first.index),
            VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_EQ(predecessorTarget.Lifecycle()->State(unrelatedPresent->first.index),
            VulkanWaylandImageState::PRESENT_QUEUED)
      << "the observer records readiness but does not recycle a queued native image";
  EXPECT_EQ(predecessorTarget.Swapchain()->PollPresentRelease(unrelatedPresent->second.identity),
            VulkanWaylandPresentReleaseStatus::RELEASED);
  EXPECT_EQ(predecessorTarget.Swapchain()->PollPresentRelease(firstPresent->second.identity),
            VulkanWaylandPresentReleaseStatus::PENDING);
  const auto afterUnrelatedRelease = authority.Snapshot();
  ASSERT_TRUE(afterUnrelatedRelease.retiring);
  EXPECT_EQ(afterUnrelatedRelease.retiring->generation, predecessorPtaGeneration);
  EXPECT_EQ(afterUnrelatedRelease.retiring->identity, predecessorPtaIdentity);
  ASSERT_TRUE(afterUnrelatedRelease.active);
  EXPECT_EQ(afterUnrelatedRelease.active->identity, target2);
  EXPECT_EQ(predecessorState->acquisitions, oldAcquiresBefore);
  EXPECT_EQ(predecessorState->presents, oldPresentsBefore);
  EXPECT_EQ(predecessorState->releasedSwapchainImages, oldReleasesBefore);
  EXPECT_EQ(predecessorState->presentFenceResets, oldFenceResetsBefore);
  EXPECT_FALSE(controller);
  EXPECT_EQ(system.RuntimeBundle(), currentRuntime);
  {
    const auto execution = executionAuthority->AcquireActive();
    ASSERT_TRUE(static_cast<bool>(execution));
    EXPECT_EQ(execution.Runtime(), currentRuntime);
  }

  // Now settle only the exact remaining fence. The owner observer clears its accepted-work
  // record; the runtime's normal quiesce path then consumes that release without reacquiring or
  // presenting on the retired drawable.
  predecessorState->presentFenceStatusByFence.emplace_back(firstFence, VK_SUCCESS);
  {
    ScopedNativeGraphStateBinding retiringOwnerBinding{*predecessorState};
    WaylandTestAccess::ObserveOwnerWsiFenceReadinessForTesting(system);
    EXPECT_FALSE(predecessorTarget.Lifecycle()->HasOwnerWsiObservationWork());
    EXPECT_TRUE(predecessorTarget.Lifecycle()->HasOutstandingPresentationOwnership());
    EXPECT_TRUE(runtime1->ProgressQuiesce());
  }
  EXPECT_FALSE(predecessorTarget.Lifecycle()->HasOutstandingPresentationOwnership());
  EXPECT_EQ(predecessorTarget.Lifecycle()->State(firstPresent->first.index),
            VulkanWaylandImageState::PRESENT_RELEASED);
  EXPECT_EQ(predecessorTarget.Lifecycle()->State(unrelatedPresent->first.index),
            VulkanWaylandImageState::PRESENT_RELEASED);
  EXPECT_EQ(predecessorState->acquisitions, oldAcquiresBefore);
  EXPECT_EQ(predecessorState->presents, oldPresentsBefore);
  EXPECT_EQ(predecessorState->releasedSwapchainImages, oldReleasesBefore);
  EXPECT_EQ(predecessorState->presentFenceResets, oldFenceResetsBefore);
  const auto afterExactRelease = authority.Snapshot();
  ASSERT_TRUE(afterExactRelease.retiring);
  EXPECT_EQ(afterExactRelease.retiring->generation, predecessorPtaGeneration);
  EXPECT_EQ(afterExactRelease.retiring->identity, predecessorPtaIdentity)
      << "native release resolves WSI ownership; PTA retirement remains separately qualified";

  // The PTA still retains the exact old physical target until its owner evidence is complete.
  // Once the WSI records are terminal and all other fixture owners are absent, the existing
  // controller reaper can retire that predecessor while keeping execution runtime 2 current.
  ASSERT_EQ(authority.CompleteRetirement(
                {promotedTargets.retiring->generation, promotedTargets.retiring->identity,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_TRUE(host.IsNativeGraphStateBoundTo(*currentRuntime));
  const auto retirementProgress = controllerRaw->Progress();
  EXPECT_EQ(retirementProgress, VulkanRuntimeGenerationProgress::CURRENT);
  EXPECT_EQ(controllerRaw->CurrentExecutionRuntime(), currentRuntime);
  EXPECT_EQ(TEST::VulkanRuntimeGenerationControllerTestAccess::RetainedPredecessorRuntime(
                *controllerRaw),
            nullptr);
  EXPECT_NE(std::find(host.retired.begin(), host.retired.end(), runtime1), host.retired.end());
  EXPECT_NE(std::find(host.detached.begin(), host.detached.end(), runtime1), host.detached.end());

  const auto oldAcquiresAfterRetirement = predecessorState->acquisitions;
  const auto oldPresentsAfterRetirement = predecessorState->presents;
  const auto oldReleasesAfterRetirement = predecessorState->releasedSwapchainImages;
  const auto oldResetsAfterRetirement = predecessorState->presentFenceResets;
  {
    ScopedNativeGraphStateBinding retiringOwnerBinding{*predecessorState};
    WaylandTestAccess::ObserveOwnerWsiFenceReadinessForTesting(system);
  }
  EXPECT_EQ(predecessorState->acquisitions, oldAcquiresAfterRetirement);
  EXPECT_EQ(predecessorState->presents, oldPresentsAfterRetirement);
  EXPECT_EQ(predecessorState->releasedSwapchainImages, oldReleasesAfterRetirement);
  EXPECT_EQ(predecessorState->presentFenceResets, oldResetsAfterRetirement);
  EXPECT_EQ(controllerRaw->CurrentExecutionRuntime(), currentRuntime);
  EXPECT_TRUE(system.GetPresentationTargetAuthority().Snapshot().active);
  EXPECT_EQ(system.GetPresentationTargetAuthority().Snapshot().active->identity, target2);
}

TEST_F(VulkanNativeGraphGenerationControllerPresentReleaseTest,
       TwoCompleteNativeReplacementCyclesDrainGuiAndReconstructOnBackTarget)
{
  for (uint64_t generation : {2u, 3u})
  {
    auto* oldRuntime = controller.CurrentExecutionRuntime();
    ASSERT_NE(oldRuntime, nullptr);
    auto& oldState = *host.states.back();
    ASSERT_TRUE(host.IsNativeGraphStateBoundTo(*oldRuntime));
    ASSERT_EQ(host.NativeGraphStateFor(*oldRuntime), &oldState);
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
    const auto* oldLifecycle = oldRuntime->WaylandTarget()->Target().Lifecycle();
    std::ostringstream wsiState;
    for (uint32_t image = 0; image < oldRuntime->WaylandTarget()->Target().Swapchain()->ImageCount();
         ++image)
    {
      const auto* record = oldLifecycle->Record(image);
      wsiState << " image=" << image << ":state="
               << static_cast<int>(oldLifecycle->State(image))
               << ":presentOp=" << (record && record->presentOperation.has_value())
               << ":releaseFence="
               << (record && record->presentOperation &&
                   record->presentOperation->releaseFenceRequired);
    }
    ASSERT_TRUE(DrainUntilGeneration(generation))
        << "state=" << static_cast<int>(controller.CurrentState())
        << " admitted=" << controller.AdmittedGeneration()
        << " requested=" << controller.LatestRequestedGeneration()
        << " runtimes=" << host.states.size()
        << " attached=" << host.attached.size()
        << " oldRuntimeState=" << static_cast<int>(oldRuntime->State())
        << " locallyQuiescent=" << oldRuntime->IsLocallyQuiescent()
        << " ownership=" << ::testing::PrintToString(oldRuntime->ObserveOutstandingOwnership())
        << " ownerProgressCalls=" << host.retiredResourceProgressCalls
        << " snapshot=" << ::testing::PrintToString(oldRuntime->ShutdownProgressSnapshot())
        << " wsi=" << wsiState.str()
        << " presentFenceRecords=" << host.states.back()->presentFences.size();
    ASSERT_NE(controller.CurrentExecutionRuntime(), nullptr);
    EXPECT_TRUE(host.IsNativeGraphStateBoundTo(*controller.CurrentExecutionRuntime()));
    EXPECT_NE(host.NativeGraphStateFor(*controller.CurrentExecutionRuntime()), &oldState)
        << "the replacement must use its own fake callback state, not its predecessor's";
    EXPECT_EQ(host.states.size(), generation);
    EXPECT_EQ(controller.AdmittedGeneration(), generation);
    EXPECT_EQ(controller.RuntimeInstanceGeneration(), generation);
    EXPECT_EQ(host.retired.size(), generation - 1);
    EXPECT_EQ(host.detached.size(), generation - 1);
    EXPECT_EQ(host.builtDrawableGenerations.back(), generation);
    EXPECT_FALSE(controller.CurrentExecutionRuntime()->OutputGraph()->Publication().Current());

    if (generation == 2)
    {
      auto* replacement = controller.CurrentExecutionRuntime();
      auto& replacementState = *host.states.back();
      const auto completeGuiFrameToRetirement = [replacement, &replacementState]() {
        if (!replacement || !replacement->IsActive() || !replacement->FrameCoordinator() ||
            !replacement->OutputGraph() || !replacement->PresentationGraph())
          return false;

        // Admit exactly the GUI frame just ended, then drive its existing transaction directly.
        // Re-entering normal native progression after completion would legitimately admit another
        // frame from retained GUI content, so it cannot be used as a "wait until globally empty"
        // loop for an active runtime.
        auto& frameCoordinator = *replacement->FrameCoordinator();
        static_cast<void>(replacement->ProgressNativeFrameWork());
        for (unsigned int i = 0;
             i < 8 && frameCoordinator.State() == VulkanRuntimeFrameCoordinatorStatus::PENDING;
             ++i)
          static_cast<void>(frameCoordinator.Reconcile());
        if (frameCoordinator.State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE ||
            !replacement->OutputGraph()->Publication().Current())
          return false;

        if (replacement->Generation() == 2)
          replacementState.nextPresentFenceStatus = VK_NOT_READY;
        const auto submission = replacement->PresentCompletedNativeFrame();
        if (submission.presentation !=
            VulkanRuntimeBundle::VulkanNativePresentationDisposition::SUBMITTED)
          return false;
        // The mock Vulkan queue does not complete submissions automatically in this scenario.
        // Deliver completion for the exact presentation submission before checking that its
        // publication reader and command ownership have retired.
        replacementState.completedValue = replacementState.lastTimelineSignalValue;
        auto& presentation = replacement->PresentationGraph()->Coordinator();
        for (unsigned int i = 0; i < 8 && presentation.IsPending(); ++i)
          static_cast<void>(presentation.Reconcile());
        const bool pendingAfterPresentation = presentation.IsPending();
        const bool publicationRetired =
            !replacement->OutputGraph()->Publication().Current() ||
            replacement->OutputGraph()->Publication().Retire();
        if (pendingAfterPresentation || !publicationRetired)
          return false;
        const auto ownership = replacement->ObserveOutstandingOwnership();
        // A successful native present intentionally retains WSI image ownership until the
        // exact present-fence release is consumed by owner/quiesce progression. All GPU and
        // output readers for this GUI frame must already be retired here.
        return !ownership.gui && !ownership.composition && !ownership.output &&
               ownership.presentation && replacement->Foundation()->Commands().IsQuiescent();
      };

      auto& gui = replacement->GuiGraph()->Frame();
      ASSERT_EQ(gui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
      EXPECT_EQ(replacementState.draw.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
      ASSERT_EQ(gui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
      ASSERT_TRUE(completeGuiFrameToRetirement())
          << "active GUI frame did not progress through its exact output/presentation retirement";
      ASSERT_EQ(gui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
      EXPECT_EQ(replacementState.draw.attachment.loadOp, VK_ATTACHMENT_LOAD_OP_CLEAR);
      ASSERT_EQ(gui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
      ASSERT_TRUE(completeGuiFrameToRetirement());
      if (generation == 2)
      {
        ASSERT_EQ(replacementState.presentFences.size(), 2U);
        // Model the later status of each exact WSI present fence. The controller's next
        // owner/quiesce progression must consume these identities before retiring generation 2.
        for (const auto& present : replacementState.presentFences)
          replacementState.presentFenceStatusByFence.emplace_back(present.fence, VK_SUCCESS);
      }
      EXPECT_FALSE(replacement->ObserveOutstandingOwnership().gui);
      EXPECT_FALSE(replacement->CompositionGraph()->HasOutstandingOwnership());
      EXPECT_FALSE(replacement->OutputGraph()->Targets().HasOutstandingOwnership());
      EXPECT_TRUE(replacement->Foundation()->Commands().IsQuiescent());
    }
  }

  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 2, 3}));
  EXPECT_EQ(host.retired.size(), 2u);
  EXPECT_EQ(host.detached.size(), 2u);
  EXPECT_EQ(controller.AdmittedGeneration(), 3u);
  EXPECT_EQ(controller.LatestRequestedGeneration(), 3u);
  EXPECT_EQ(controller.RuntimeInstanceGeneration(), 3u);
  EXPECT_TRUE(controller.CurrentExecutionRuntime()->HasNativeGraph());
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ProductionBeginRenderDrivesTwoRealReplacementCycles)
{
  for (uint64_t generation : {2u, 3u})
  {
    const auto baseRenderCallsBefore = host.baseRenderCalls;
    auto* oldRuntime = controller.CurrentExecutionRuntime();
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
    }

    ASSERT_TRUE(controller.IsActive());
    EXPECT_EQ(controller.AdmittedGeneration(), generation);
    EXPECT_EQ(controller.LatestRequestedGeneration(), generation);
    EXPECT_EQ(controller.RuntimeInstanceGeneration(), generation);
    EXPECT_TRUE(replacementFrameAdmitted);
    // REALIZING can be entered and committed inside one BeginRender/Progress call; assert the
    // exact resulting realization instead of requiring observers to sample a transient state.
    EXPECT_EQ(host.baseRenderCalls, baseRenderCallsBefore + 1);
    EXPECT_EQ(host.builtDrawableGenerations.back(), generation);
    EXPECT_EQ(host.retired.size(), generation - 1);
    EXPECT_EQ(host.detached.size(), generation - 1);
    EXPECT_TRUE(host.retiredAfterQuiescence.back());
    EXPECT_TRUE(controller.CurrentExecutionRuntime()->HasNativeGraph());
  }

  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1, 2, 3}));
  EXPECT_EQ(host.retired.size(), 2u);
  EXPECT_EQ(host.detached.size(), 2u);
  EXPECT_EQ(host.baseRenderCalls, 2u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RuntimeReplacementRetainsExactOwnerUntilPresentationLeavesActive)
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
  host.presentationAuthority = &presentationAuthority;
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

  auto* oldRuntime = controller.CurrentExecutionRuntime();
  ASSERT_NE(oldRuntime, nullptr);
  host.activePresentationOwner = oldRuntime;
  host.activePresentationOwnerGeneration = targets.active->generation.value;
  host.activePresentationOwnerIdentity = targets.active->identity;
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
  EXPECT_EQ(controller.FindCommittedRuntimeForPresentationTarget(
                targets.active->generation, targets.active->identity),
            oldRuntime)
      << "physical ownership follows the exact ACTIVE target even while the committed runtime "
         "is quiescing execution admission";

  bool generation3Admitted = false;
  for (unsigned int i = 0; i < 96 && !generation3Admitted; ++i)
  {
    oldState.completedValue = std::max(oldState.completedValue, oldState.lastTimelineSignalValue);
    generation3Admitted = controller.BeginRender();
    EXPECT_EQ(presentationAuthority.Snapshot().retiring->generation,
              targets.retiring->generation);
  }

  ASSERT_TRUE(generation3Admitted);
  // A successful replacement proves realization even if the intermediate REALIZING state was
  // not externally observable between bounded BeginRender calls.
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

  // Runtime 3 is current, but target 2 is still the physically ACTIVE presentation. Every
  // ordinary controller progression must preserve runtime 2 as the exact retained owner and must
  // not begin its resource retirement.
  auto* currentRuntime = controller.CurrentExecutionRuntime();
  ASSERT_NE(currentRuntime, nullptr);
  ASSERT_NE(currentRuntime, oldRuntime);
  auto executionAuthority =
      KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
          ExecutionAuthority(controller);
  ASSERT_NE(executionAuthority, nullptr);
  ASSERT_EQ(executionAuthority->AcquireActive().Runtime(), currentRuntime);
  const auto retirementProgressCount = [&]()
  {
    return host.retiredResourceProgressCalls;
  };
  const auto retirementProgressBeforeActiveHold = retirementProgressCount();
  for (unsigned int i = 0; i < 4; ++i)
  {
    EXPECT_EQ(presentationAuthority.Snapshot().active->generation,
              targets.active->generation);
    EXPECT_EQ(host.ResolveExactActivePresentationOwner(), oldRuntime);
    static_cast<void>(controller.BeginRender());
    EXPECT_EQ(controller.CurrentExecutionRuntime(), currentRuntime);
    EXPECT_EQ(executionAuthority->AcquireActive().Runtime(), currentRuntime);
    EXPECT_EQ(host.ResolveExactActivePresentationOwner(), oldRuntime);
    EXPECT_EQ(retirementProgressCount(), retirementProgressBeforeActiveHold);
    EXPECT_EQ(std::find(host.retired.begin(), host.retired.end(), oldRuntime), host.retired.end());
  }

  // Complete target 1's normal retirement, then activate the already-preparing target 3. Only
  // this presentation-authority transition moves target 2 out of ACTIVE and permits runtime 2 to
  // retire on the next normal controller progression.
  // Target 1 is already RETIRING; exact complete retirement evidence frees the slot.
  ASSERT_EQ(presentationAuthority.CompleteRetirement(
                {afterReplacement.retiring->generation,
                 afterReplacement.retiring->identity,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto beforeTarget3Activation = presentationAuthority.Snapshot();
  ASSERT_TRUE(beforeTarget3Activation.preparing);
  ASSERT_TRUE(beforeTarget3Activation.active);
  const auto target3Ticket = presentationAuthority.PrepareActivation(
      {beforeTarget3Activation.preparing->generation,
       beforeTarget3Activation.preparing->identity, PresentationTargetReadiness::READY,
       PresentationTargetReadiness::READY, PresentationTargetReadiness::READY},
      beforeTarget3Activation.active->generation);
  ASSERT_TRUE(target3Ticket);
  ASSERT_EQ(presentationAuthority.CommitActivation(*target3Ticket),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto afterTarget3Activation = presentationAuthority.Snapshot();
  ASSERT_TRUE(afterTarget3Activation.active);
  ASSERT_TRUE(afterTarget3Activation.retiring);
  EXPECT_EQ(afterTarget3Activation.active->identity, target3);
  EXPECT_EQ(afterTarget3Activation.retiring->identity, target2);
  EXPECT_EQ(executionAuthority->AcquireActive().Runtime(), currentRuntime);
  host.activePresentationOwner = currentRuntime;
  host.activePresentationOwnerGeneration = afterTarget3Activation.active->generation.value;
  host.activePresentationOwnerIdentity = afterTarget3Activation.active->identity;
  // The target-2 runtime still occupies the retained slot, so a host-stageable semantic
  // successor for current target 3 must leave the active execution route untouched.
  VulkanNativeOutputPolicyAuthority outputPolicyAuthority;
  ASSERT_EQ(outputPolicyAuthority
                .RequestSystemNeutral(OutputSurfaceEncoding::SDR,
                                      OutputColorPrimaries::BT709)
                .status,
            VulkanNativeOutputPolicyRequestStatus::UNCHANGED);
  host.allowActiveCandidatePreparation = true;
  auto environmentSuccessor = host.recipe;
  environmentSuccessor.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = environmentSuccessor;
  ASSERT_TRUE(controller.SetRecipe(environmentSuccessor));
  for (unsigned int i = 0; i < 3; ++i)
  {
    auto firstFrameLease = executionAuthority->AcquireActive();
    ASSERT_TRUE(static_cast<bool>(firstFrameLease));
    ASSERT_EQ(firstFrameLease.Runtime(), currentRuntime);
    EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::CURRENT);
    EXPECT_TRUE(controller.IsActive());
    EXPECT_EQ(controller.CurrentExecutionRuntime(), currentRuntime);
    EXPECT_TRUE(executionAuthority->ObserveExecution().active.published);
    EXPECT_FALSE(executionAuthority->ObserveExecution().candidate.published);
    firstFrameLease = {};
    EXPECT_TRUE(controller.BeginRender());
    EXPECT_EQ(controller.CurrentExecutionRuntime(), currentRuntime);
    EXPECT_EQ(controller.RuntimeInstanceGeneration(), 3U);
    EXPECT_EQ(controller.AdmittedGeneration(), 3U);
    EXPECT_EQ(host.ResolveExactActivePresentationOwner(), currentRuntime);
    EXPECT_TRUE(executionAuthority->ObserveExecution().active.published);
    EXPECT_FALSE(executionAuthority->ObserveExecution().candidate.published);
    EXPECT_EQ(std::find(host.retired.begin(), host.retired.end(), oldRuntime), host.retired.end());
  }
  const auto target2Retiring = presentationAuthority.Snapshot().retiring;
  ASSERT_TRUE(target2Retiring);
  EXPECT_TRUE(host.RuntimeRequiredByPresentationAuthority(*oldRuntime));
  ASSERT_EQ(presentationAuthority.CompleteRetirement(
                {target2Retiring->generation, target2Retiring->identity,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE,
                 PresentationTargetRetirementEvidenceState::COMPLETE}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_FALSE(host.RuntimeRequiredByPresentationAuthority(*oldRuntime));
  static_cast<void>(controller.BeginRender());
  EXPECT_NE(std::find(host.retired.begin(), host.retired.end(), oldRuntime), host.retired.end());

  bool environmentSuccessorCommitted = false;
  for (unsigned int i = 0; i < 48 && !environmentSuccessorCommitted; ++i)
  {
    const auto progress = controller.Progress();
    ASSERT_NE(progress, VulkanRuntimeGenerationProgress::UNAVAILABLE);
    ASSERT_NE(progress, VulkanRuntimeGenerationProgress::SHUTDOWN);
    const auto* activeRuntime = controller.CurrentExecutionRuntime();
    environmentSuccessorCommitted =
        activeRuntime && activeRuntime->OutputEnvironment() &&
        activeRuntime->OutputEnvironment()->Identity() == OutputEnvironmentIdentity{1, 2};
    if (activeRuntime)
    {
      const auto observation = executionAuthority->ObserveExecution();
      EXPECT_TRUE(observation.active.published || observation.candidate.published);
    }
  }
  ASSERT_TRUE(environmentSuccessorCommitted);
  EXPECT_TRUE(controller.IsActive());
  EXPECT_EQ(controller.AdmittedGeneration(), 3U);
  EXPECT_EQ(controller.CurrentExecutionRuntime()->OutputEnvironment()->Identity(),
            (OutputEnvironmentIdentity{1, 2}));
  EXPECT_TRUE(executionAuthority->ObserveExecution().active.published);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       ProductionBeginRenderDrainsBeforeShutdownWithoutBuildingReplacement)
{
  auto* oldRuntime = controller.CurrentExecutionRuntime();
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

TEST_F(VulkanNativeGraphGenerationControllerPresentReleaseTest,
       PresentationInFlightBlocksReplacementUntilRealDrainCompletes)
{
  auto* oldRuntime = controller.CurrentExecutionRuntime();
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

TEST_F(VulkanNativeGraphGenerationControllerPresentReleaseTest,
       OutputBackpressureDrainsBeforeControllerReplacement)
{
  auto* oldRuntime = controller.CurrentExecutionRuntime();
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
        value.outputTransform.videoProvenance->renderTargetAdapterGeneration;
    value.realizationGeneration = oldRuntime->SwapchainGeneration();
    return value;
  };
  const auto submitGuiAndStartComposition = [&]()
      -> std::optional<VulkanRuntimeFrameCoordinatorStatus> {
    auto& frame = oldRuntime->GuiGraph()->Frame();
    const auto begin = frame.BeginFrame();
    if (begin != VulkanGuiFrameStatus::SUCCESS)
    {
      ADD_FAILURE() << "BeginFrame failed: " << static_cast<int>(begin);
      return std::nullopt;
    }
    const auto end = frame.EndFrame();
    if (end != VulkanGuiFrameStatus::SUCCESS)
    {
      ADD_FAILURE() << "EndFrame failed: " << static_cast<int>(end);
      return std::nullopt;
    }
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    const auto poll = frame.Poll();
    if (poll != VulkanGuiConsumerStatus::RECORDED)
    {
      ADD_FAILURE() << "GUI consumer did not record: " << static_cast<int>(poll)
                    << " guiLease=" << frame.HasUnconsumedCompletedLease()
                    << " coordinator=" << static_cast<int>(oldRuntime->FrameCoordinator()->State());
      return std::nullopt;
    }
    return oldRuntime->FrameCoordinator()->Advance(input());
  };
  const auto completeComposition = [&]() {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    return oldRuntime->FrameCoordinator()->Reconcile();
  };

  const auto firstSubmission = submitGuiAndStartComposition();
  ASSERT_TRUE(firstSubmission);
  EXPECT_EQ(*firstSubmission, VulkanRuntimeFrameCoordinatorStatus::PENDING);
  EXPECT_EQ(completeComposition(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  EXPECT_EQ(oldRuntime->FrameCoordinator()->Reconcile(),
            VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(oldRuntime->OutputGraph()->Publication().Current());
  const auto& outputExecutor = oldRuntime->OutputGraph()->FusedExecutor();
  const auto submissionsBeforeBackpressure = outputExecutor.SubmissionCount();
  const auto blockedSubmission = submitGuiAndStartComposition();
  ASSERT_TRUE(blockedSubmission);
  EXPECT_EQ(*blockedSubmission, VulkanRuntimeFrameCoordinatorStatus::CPU_BUSY)
      << "the fused output cannot consume another target while A remains published";
  EXPECT_EQ(outputExecutor.SubmissionCount(), submissionsBeforeBackpressure);
  EXPECT_EQ(outputExecutor.State(), VulkanFusedOutputExecutorStatus::IDLE);
  EXPECT_FALSE(outputExecutor.HasOutputLease());
  EXPECT_FALSE(oldRuntime->CompositionGraph()->HasOutstandingOwnership());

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
  // Complete A's *accepted* native presentation before withdrawing its publication.
  // B may be GPU-complete, but it cannot publish until that exact reader is finished.
  auto& presentedA = oldRuntime->PresentationGraph()->Coordinator();
  for (unsigned int i = 0; i < 16 && presentedA.IsPending(); ++i)
  {
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    static_cast<void>(presentedA.Reconcile());
  }
  ASSERT_FALSE(presentedA.IsPending()) << "A's exact native reader must finish first";
  ASSERT_FALSE(state.presentFences.empty()) << "Accepted native present must carry its release fence";
  if (oldRuntime->OutputGraph()->Publication().Current())
  {
    ASSERT_TRUE(oldRuntime->OutputGraph()->Publication().Retire());
  }
  EXPECT_FALSE(oldRuntime->OutputGraph()->Targets().HasOutstandingOwnership())
      << "A's matching feedback and publication retirement release the fused target";
  const auto retrySubmission = submitGuiAndStartComposition();
  ASSERT_TRUE(retrySubmission);
  EXPECT_EQ(*retrySubmission, VulkanRuntimeFrameCoordinatorStatus::PENDING)
      << "the same owner can submit advancing work after the exact target is released";
  ASSERT_TRUE(oldRuntime->OutputGraph()->HasOutstandingOwnership());
  EXPECT_FALSE(oldRuntime->CompositionGraph()->HasOutstandingOwnership());

  // The controller must initiate replacement: manually quiescing the bundle first
  // bypasses the authoritative drawable/physical-target transition.
  host.drawableGeneration = 2;
  EXPECT_EQ(controller.Progress(), VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_EQ(host.attached.size(), 1u);
  EXPECT_EQ(host.attached.front(), oldRuntime);
  EXPECT_EQ(state.outputDrawCalls, 0u)
      << "the retired split output pass is absent after fusion";
  EXPECT_EQ(state.fusedOutputDrawCalls, 2u)
      << "A and the advancing output each use one fused submission";
  const bool replaced = DrainUntilGeneration(2);
  if (!replaced)
  {
    ADD_FAILURE() << "Generation replacement blocked: runtime="
                  << ::testing::PrintToString(oldRuntime->ShutdownProgressSnapshot())
                  << " outputPoolOutstanding="
                  << oldRuntime->OutputGraph()->Targets().HasOutstandingOwnership()
                  << " outputExecutor="
                  << static_cast<int>(oldRuntime->OutputGraph()->FusedExecutor().State());
  }
  EXPECT_EQ(state.fusedOutputDrawCalls, 2u);
  // DRAIN consumes B's original fused output lease; it cannot invent an unaccepted second
  // Wayland submission after quiescence has revoked fresh presentation authority.
  EXPECT_EQ(state.presents, 1u);
  EXPECT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(controller.AdmittedGeneration(), 2u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       FinalShutdownLeavesSubmittedCompositionCommandForItsOwningExecutor)
{
  auto* runtime = controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime, nullptr);
  auto foundation = runtime->FoundationDomain();
  ASSERT_TRUE(foundation);
  auto& state = *host.states.back();
  state.autoComplete = false;

  auto& frame = runtime->GuiGraph()->Frame();
  ASSERT_EQ(frame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(frame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
  ASSERT_EQ(frame.Poll(), VulkanGuiConsumerStatus::RECORDED);

  VulkanRuntimeFrameInput input;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.compositionMode = VulkanCompositionMode::GUI_ONLY;
  input.outputTransform = TEST::OutputContract(runtime->CompositionGraph()->ExecutionContext());
  input.outputTransformGeneration =
      input.outputTransform.videoProvenance->renderTargetAdapterGeneration;
  input.realizationGeneration = runtime->SwapchainGeneration();
  ASSERT_EQ(runtime->FrameCoordinator()->Advance(input),
            VulkanRuntimeFrameCoordinatorStatus::PENDING);
  ASSERT_EQ(runtime->CompositionGraph()->LegacyExecutor(), nullptr);
  ASSERT_NE(runtime->OutputGraph(), nullptr);
  ASSERT_TRUE(runtime->OutputGraph()->FusedExecutor().HasPendingCompletionToken());
  ASSERT_FALSE(runtime->ObserveOutstandingOwnership().Empty());

  const auto commandObservation = foundation->ObserveShutdown();
  ASSERT_FALSE(commandObservation.obligations.empty());
  const auto compositionCompletion =
      runtime->OutputGraph()->FusedExecutor().PendingCompletionValue();
  ASSERT_GT(compositionCompletion, 0U);
  ASSERT_TRUE(std::any_of(commandObservation.obligations.begin(),
                          commandObservation.obligations.end(),
                          [&](const VulkanCommandShutdownObligation& obligation) {
                            return obligation.completion.timelineValue == compositionCompletion &&
                                   obligation.action ==
                                       VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION;
                          }));

  // The SDR output graph is realized after CreateNative. Its command must still
  // carry the exact immutable runtime origin, not UNKNOWN provenance that lets
  // generic foundation shutdown consume the slot ahead of its graph executor.
  ASSERT_NE(runtime->OutputGraph(), nullptr);
  const auto& outputExecutor = runtime->OutputGraph()->FusedExecutor();
  ASSERT_EQ(outputExecutor.State(), VulkanFusedOutputExecutorStatus::PENDING);
  const uint64_t outputCompletion = outputExecutor.CompletionToken().timelineValue;
  ASSERT_GT(outputCompletion, 0U);
  const auto outputCommand = std::find_if(
      commandObservation.obligations.begin(), commandObservation.obligations.end(),
      [outputCompletion](const VulkanCommandShutdownObligation& obligation) {
        return obligation.completion.timelineValue == outputCompletion &&
               obligation.action == VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION;
      });
  ASSERT_NE(outputCommand, commandObservation.obligations.end());
  EXPECT_TRUE(outputCommand->origin.IsValid());
  EXPECT_TRUE(outputCommand->origin.runtimeLocalDependenciesQualified);
  EXPECT_EQ(outputCommand->origin, runtime->CommandOrigin());

  // One fused accepted command remains pending. Its first exact wait times out and a later
  // wait observes completion; shutdown must retain the same command and origin.
  ASSERT_EQ(compositionCompletion, outputCompletion);
  ASSERT_LT(state.completedValue, outputCompletion);
  state.completeOnExactShutdownWait = true;
  state.exactShutdownWaitTimeouts = 1;
  EXPECT_EQ(controller.ProgressFinalShutdown(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_GE(state.waitCalls, 2U)
      << "a transient exact-wait timeout must preserve quiescence and retry the same token";
  EXPECT_EQ(state.waitTimeout, UINT64_MAX)
      << "shutdown retries the exact unbounded Vulkan timeline wait, not a timed poll";
  EXPECT_GE(std::count(state.waitedValues.begin(), state.waitedValues.end(), outputCompletion), 2)
      << "the same exact output token must remain pending, then complete on the retry";
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  ASSERT_EQ(host.retiredAfterQuiescence.size(), 1U);
  EXPECT_TRUE(host.retiredAfterQuiescence.front())
      << "Fallback snapshot: " << ::testing::PrintToString(host.terminalAuthoritySnapshots);
  EXPECT_EQ(host.terminalAuthorityAttempts, 0U)
      << "Fallback snapshot: " << ::testing::PrintToString(host.terminalAuthoritySnapshots);
  EXPECT_TRUE(foundation->Commands().IsQuiescent());
}

TEST_F(VulkanNativeGraphGenerationControllerTest, ShutdownDuringRealGuiDrainNeverBuildsReplacement)
{
  auto* oldRuntime = controller.CurrentExecutionRuntime();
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
  EXPECT_EQ(controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_EQ(host.builtDrawableGenerations, (std::vector<uint64_t>{1}));
  EXPECT_EQ(host.retired.size(), 1u);
  EXPECT_EQ(host.detached.size(), 1u);
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RevokedHdrCandidateDrainsLocalGuiBeforeForeignCommandsComplete)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  auto* const candidate = StageHeldPqVideoCandidate();
  ASSERT_NE(candidate, nullptr);
  const auto owner = candidate->OwnerInstanceIdentity();
  const auto weak = TEST::VulkanRuntimeGenerationControllerTestAccess::StagedCandidate(controller);
  ASSERT_TRUE(candidate->GuiGraph()->Frame().HasDefinedContent());
  auto& predecessorState = *host.states.front();
  predecessorState.autoComplete = false;
  ASSERT_TRUE(AcceptGuiFrame(*predecessor));
  ASSERT_GT(predecessor->ObserveRuntimeCommands().runtimeOutstanding, 0U);
  // Finish only the candidate's already accepted initial composition/output.
  for (unsigned pass = 0; pass < 24 &&
       candidate->FrameCoordinator()->State() != VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
       ++pass)
  {
    auto& state = *host.states.back();
    state.completedValue = state.lastTimelineSignalValue;
    static_cast<void>(candidate->ProgressCandidateVideoExecution());
  }
  // A selected input can be installed while its exact producer target is not ready.
  // This is a selection description, not a target lease or accepted GPU operation.
  VulkanRuntimeFrameInput::VideoFrame selected;
  selected.source = {9, 42, 3};
  selected.rendererExecutionGeneration = 12;
  selected.runtimeGeneration = candidate->Generation();
  const auto extent = candidate->CompositionGraph()->Extent();
  selected.geometry = KODI::VIDEO::ResolvedPresentationGeometry{
      selected.source, {1}, candidate->OutputPresentationTargetIdentity(),
      {candidate->OutputPresentationTargetGeneration()}, {1, 1},
      {extent.width, extent.height}, {extent.width, extent.height},
      {0, 0, double(extent.width), double(extent.height)},
      {0, 0, double(extent.width), double(extent.height)},
      {0, 0, double(extent.width), double(extent.height)},
      KODI::VIDEO::VideoQuarterTurn::DEG_0, KODI::VIDEO::VideoSpatialWarp::LINEAR,
      {0, 0, extent.width, extent.height}, true};
  const auto placement = MakeVulkanCompositionVideoPlacement(*selected.geometry, extent);
  ASSERT_TRUE(placement);
  selected.placement = *placement;
  ASSERT_TRUE(selected.IsValid());
  ASSERT_TRUE(candidate->SetPresentedVideoFrame(true, selected));
  ASSERT_EQ(candidate->FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  auto replacement = host.recipe;
  replacement.outputEnvironment = TEST::OutputEnvironment(1, 2, 250.0F);
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  ASSERT_EQ(candidate->State(), VulkanRuntimeState::QUIESCING);
  EXPECT_FALSE(candidate->CanAcceptNewWork());
  host.descriptionOwnerExecutor->nextEnqueueResult.reset();
  static_cast<void>(candidate->ProgressQuiesce());
  std::vector<uint64_t> key;
  candidate->GuiGraph()->AppendOwnershipDiagnosticKey(key);
  std::ostringstream details;
  for (auto value : key) details << value << ':';
  SCOPED_TRACE(::testing::Message() << "owner=" << owner.value
      << " coordinator=" << static_cast<int>(candidate->FrameCoordinator()->State())
      << " guiState=" << static_cast<int>(candidate->GuiGraph()->Frame().State())
      << " guiContent=" << candidate->GuiGraph()->Frame().HasDefinedContent()
      << " ownershipKey=" << details.str());
  EXPECT_FALSE(candidate->ObserveOutstandingOwnership().gui);
  EXPECT_TRUE(candidate->IsLocallyQuiescent());
  EXPECT_GT(predecessor->ObserveRuntimeCommands().runtimeOutstanding, 0U);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  static_cast<void>(controller.Progress());
  static_cast<void>(controller.Progress());
  EXPECT_TRUE(weak.expired());
  ASSERT_NE(controller.StagedExecutionRuntime(), nullptr);
  EXPECT_NE(controller.StagedExecutionRuntime()->OwnerInstanceIdentity(), owner);
  EXPECT_TRUE(predecessor->IsActive());
  predecessorState.completedValue = predecessorState.lastTimelineSignalValue;
  static_cast<void>(predecessor->GuiGraph()->Frame().Poll());
  FinishMockShutdown();
}

TEST_F(VulkanNativeGraphGenerationControllerTest,
       RevokedHdrCandidateRetiresCompletedGuiWithUnconsumedVideoSelection)
{
  auto* const predecessor = controller.CurrentExecutionRuntime();
  ASSERT_NE(predecessor, nullptr);
  EXPECT_FALSE(predecessor->AuthorizeUnpresentedCandidateRetirement());
  auto* const candidate = StageHeldPqVideoCandidate(false);
  ASSERT_NE(candidate, nullptr);
  ASSERT_EQ(candidate->State(), VulkanRuntimeState::PREPARING);
  const auto owner = candidate->OwnerInstanceIdentity();
  const auto target = candidate->OutputPresentationTargetIdentity();
  const auto generation = candidate->OutputPresentationTargetGeneration();
  const auto description = candidate->CandidateImageDescription()->GetPhysicalCompletionRecord();
  const auto weak = TEST::VulkanRuntimeGenerationControllerTestAccess::StagedCandidate(controller);
  ASSERT_EQ(candidate->Foundation(), predecessor->Foundation());
  auto* const candidateRuntimeState = host.NativeGraphStateFor(*candidate);
  ASSERT_NE(candidateRuntimeState, nullptr);
  // Candidate and predecessor share the same Vulkan device, command pool and completion
  // authority. Timeline callbacks therefore belong to the fake state registered for that device,
  // not the candidate's separately allocated runtime-lifecycle state.
  auto* const foundationState =
      TEST::NativeGraphStateForDevice(candidate->Foundation()->Device().Get());
  ASSERT_NE(foundationState, nullptr);
  ASSERT_EQ(foundationState, host.NativeGraphStateFor(*predecessor));
  ASSERT_NE(foundationState, candidateRuntimeState);
  auto& state = *foundationState;
  for (unsigned pass = 0; pass < 24; ++pass)
  {
    const auto observation = controller.StagedPreparationObservation();
    if (candidate->IsCandidateVideoExecutionReady() &&
        candidate->FrameCoordinator()->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE &&
        observation &&
        observation->armState == VulkanRuntimePresentationArmState::HELD_FOR_CORRELATION)
      break;
    state.completedValue = state.lastTimelineSignalValue;
    {
      TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
      static_cast<void>(controller.Progress());
    }
  }
  std::ostringstream nativeStates;
  for (std::size_t i = 0; i < host.states.size(); ++i)
    nativeStates << i << "[signals=" << host.states[i]->lastTimelineSignalValue
                 << ",completed=" << host.states[i]->completedValue
                 << ",submissions=" << host.states[i]->submissions.size()
                 << ",queries=" << host.states[i]->counterQueries << "];";
  SCOPED_TRACE(::testing::Message()
               << "foundationNativeStateMatches="
               << (TEST::NativeGraphStateForDevice(candidate->Foundation()->Device().Get()) == &state)
               << " globalIsCandidate=" << (TEST::g_nativeGraphState == &state)
               << " coordinator="
               << static_cast<int>(candidate->FrameCoordinator()->State())
               << " lastSignal=" << state.lastTimelineSignalValue
               << " completed=" << state.completedValue
               << " submissions=" << state.submissions.size()
               << " guiFrameState="
               << static_cast<int>(candidate->GuiGraph()->Frame().State())
               << " guiContent=" << candidate->GuiGraph()->Frame().HasDefinedContent()
               << " compositionState="
               << static_cast<int>(candidate->CompositionGraph()->LegacyStateForDiagnostics())
               << " compositionToken="
               << candidate->CompositionGraph()->LegacyPendingCompletionValue()
               << " allNativeStates=" << nativeStates.str()
               << " lastMode="
               << static_cast<int>(candidate->FrameCoordinator()->LastAcceptedCompositionMode()));
  ASSERT_EQ(candidate->FrameCoordinator()->State(), VulkanRuntimeFrameCoordinatorStatus::COMPLETE);
  ASSERT_TRUE(candidate->IsCandidateVideoExecutionReady());

  VulkanRuntimeFrameInput::VideoFrame selected;
  selected.source = {9, 42, 3};
  selected.rendererExecutionGeneration = 12;
  selected.runtimeGeneration = candidate->Generation();
  const auto extent = candidate->CompositionGraph()->Extent();
  selected.geometry = KODI::VIDEO::ResolvedPresentationGeometry{
      selected.source, {1}, target, {generation}, {1, 1},
      {extent.width, extent.height}, {extent.width, extent.height},
      {0, 0, double(extent.width), double(extent.height)},
      {0, 0, double(extent.width), double(extent.height)},
      {0, 0, double(extent.width), double(extent.height)},
      KODI::VIDEO::VideoQuarterTurn::DEG_0, KODI::VIDEO::VideoSpatialWarp::LINEAR,
      {0, 0, extent.width, extent.height}, true};
  const auto placement = MakeVulkanCompositionVideoPlacement(*selected.geometry, extent);
  ASSERT_TRUE(placement);
  selected.placement = *placement;
  ASSERT_TRUE(candidate->SetPresentedVideoFrame(true, selected));
  VulkanRuntimeFrameInput input;
  input.videoExpected = true;
  input.videoFrame = selected;
  input.compositionMode = VulkanCompositionMode::VIDEO_GUI;
  ASSERT_TRUE(candidate->FrameCoordinator()->HasUnconsumedAcceptedVideoInput(input));

  auto authority = TEST::VulkanRuntimeGenerationControllerTestAccess::ExecutionAuthority(controller);
  auto execution = authority->AcquireCandidate();
  ASSERT_EQ(execution.Runtime(), candidate);
  state.autoComplete = false;
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
    ASSERT_TRUE(AcceptGuiFrame(*candidate));
  }
  const auto acceptedCompletion = state.lastTimelineSignalValue;
  ASSERT_GT(acceptedCompletion, state.completedValue);
  auto replacement = host.recipe;
  ++replacement.videoOutputPreparationIntent->intentGeneration;
  ++replacement.videoOutputPreparationIntent->sourceIdentity.epoch;
  ++replacement.videoOutputPreparationIntent->sourceIdentity.timelineGeneration;
  host.recipe = replacement;
  ASSERT_TRUE(controller.SetRecipe(replacement));
  ASSERT_EQ(candidate->State(), VulkanRuntimeState::QUIESCING);
  EXPECT_FALSE(authority->AcquireCandidate());
  EXPECT_FALSE(candidate->CanAcceptNewWork());
  EXPECT_EQ(candidate->OutputPresentationTargetIdentity(), target);
  EXPECT_EQ(candidate->OutputPresentationTargetGeneration(), generation);
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
    static_cast<void>(controller.Progress());
  }
  EXPECT_FALSE(weak.expired());
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);

  execution = {};
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
    EXPECT_FALSE(candidate->ProgressQuiesce());
  }
  EXPECT_TRUE(candidate->ObserveOutstandingOwnership().gui);
  EXPECT_EQ(state.lastTimelineSignalValue, acceptedCompletion);
  state.completedValue = acceptedCompletion;
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
    static_cast<void>(candidate->GuiGraph()->Frame().Poll());
  }
  ASSERT_TRUE(candidate->GuiGraph()->Frame().HasUnconsumedCompletedLease());
  const auto gui = candidate->GuiGraph()->Targets().CurrentContentIdentity();
  ASSERT_TRUE(gui);
  EXPECT_EQ(gui->target.poolGeneration, candidate->GuiGraph()->Targets().PoolGeneration());
  EXPECT_TRUE(candidate->FrameCoordinator()->HasUnconsumedAcceptedVideoInput(input));

  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
    EXPECT_TRUE(candidate->ProgressQuiesce());
  }
  EXPECT_FALSE(candidate->ObserveOutstandingOwnership().gui);
  EXPECT_EQ(candidate->GuiGraph()->Targets().State(gui->target.slot),
            VulkanGuiTargetSlotState::FREE);
  EXPECT_EQ(candidate->State(), VulkanRuntimeState::QUIESCENT);
  EXPECT_EQ(state.lastTimelineSignalValue, acceptedCompletion);

  host.descriptionOwnerExecutor->nextEnqueueResult.reset();
  {
    TEST::ScopedNativeGraphStateBinding nativeGraphStateBinding{state};
    static_cast<void>(controller.Progress());
    static_cast<void>(controller.Progress());
  }
  EXPECT_TRUE(weak.expired());
  EXPECT_TRUE(description->GetSnapshot().complete);
  EXPECT_EQ(controller.CurrentExecutionRuntime(), predecessor);
  EXPECT_TRUE(predecessor->IsActive());
  const auto staged = controller.StagedPreparationObservation();
  ASSERT_TRUE(staged);
  EXPECT_NE(staged->candidateOwner, owner);
  EXPECT_EQ(staged->intent.sourceIdentity, replacement.videoOutputPreparationIntent->sourceIdentity);
  FinishMockShutdown();
}
