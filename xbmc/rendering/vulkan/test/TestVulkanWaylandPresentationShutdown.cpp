#include "../VulkanRuntimeBundle.h"
#include "VulkanNativeGraphTestFixture.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <utility>
#include <vector>

using namespace KODI::RENDERING::VULKAN;

namespace
{
std::optional<VulkanWaylandFrameStatus> PresentOneImage(VulkanRuntimeBundle& bundle,
                                                        uint32_t semaphoreIndex,
                                                        uint64_t markerValue,
                                                        VulkanWaylandAcquiredImage* acquiredOut =
                                                            nullptr)
{
  auto* const wayland = bundle.WaylandTarget();
  auto* const foundation = bundle.Foundation();
  if (!wayland || !foundation || !wayland->Target().IsReady())
    return std::nullopt;

  auto* const swapchain = wayland->Target().Swapchain();
  auto* const lifecycle = wayland->Target().Lifecycle();
  if (!swapchain || !lifecycle)
    return std::nullopt;

  VulkanWaylandAcquiredImage acquired;
  if (lifecycle->Acquire(*swapchain, semaphoreIndex, 0, acquired) !=
      VulkanWaylandFrameStatus::SUCCESS)
    return std::nullopt;
  if (acquiredOut)
    *acquiredOut = acquired;

  const auto presentQueue = VulkanQueueCoordinate{foundation->Device().PresentFamily(), 0};
  VulkanCompletionToken completion;
  completion.executionContext = wayland->Target().Identity().executionContext;
  completion.queue = presentQueue;
  completion.semaphore = TEST::Opaque<VkSemaphore>(0x9000 + markerValue);
  completion.timelineValue = markerValue;
  completion.presentationGeneration = swapchain->Generation();
  if (lifecycle->MarkSubmitted(acquired, completion) != VulkanWaylandFrameStatus::SUCCESS)
    return std::nullopt;

  VulkanWaylandPresentOperation operation{};
  return lifecycle->Present(*swapchain, foundation->Device().QueueAuthority(), presentQueue,
                            acquired, operation);
}

TEST(VulkanWaylandPresentationShutdownTest,
     MultiplePresentedImagesRemainPresentedUntilExactTerminalDestruction)
{
  TEST::NativeGraphState state;
  state.enableSwapchainMaintenance1 = true;
  state.presentFenceStatus = VK_NOT_READY;
  auto built = TEST::BuildGuiOnlyRuntime(state);
  ASSERT_TRUE(built.Succeeded());
  auto& bundle = *built.bundle;
  auto* const foundation = bundle.Foundation();
  auto* const wayland = bundle.WaylandTarget();
  ASSERT_NE(foundation, nullptr);
  ASSERT_NE(wayland, nullptr);
  ASSERT_EQ(wayland->CommitPresentation(1), VulkanRuntimeWaylandTargetStatus::SUCCESS);
  ASSERT_TRUE(wayland->Target().IsReady());

  const auto identity = wayland->Target().Identity();
  auto* const lifecycle = wayland->Target().Lifecycle();
  ASSERT_NE(lifecycle, nullptr);
  ASSERT_EQ(wayland->Target().Swapchain()->ImageCount(), 2U);

  for (uint32_t i = 0; i < 2; ++i)
  {
    state.queuePresentResult = VK_SUCCESS;
    const auto status = PresentOneImage(bundle, i, i + 1);
    ASSERT_TRUE(status.has_value());
    ASSERT_EQ(*status, VulkanWaylandFrameStatus::SUCCESS);
    EXPECT_EQ(lifecycle->State(i), VulkanWaylandImageState::PRESENT_QUEUED);
  }
  ASSERT_EQ(state.acquisitions, 2U);
  ASSERT_EQ(state.presents, 2U);
  EXPECT_FALSE(wayland->Target().CanDestroy());
  EXPECT_EQ(wayland->InspectFinalShutdown(nullptr, identity),
            VulkanWaylandPresentationShutdownStatus::WAITING_FOR_TERMINAL_DEVICE_AUTHORITY);

  auto staleSwapchain = identity;
  ++staleSwapchain.swapchainGeneration;
  EXPECT_EQ(wayland->InspectFinalShutdown(nullptr, staleSwapchain),
            VulkanWaylandPresentationShutdownStatus::STALE_TARGET);
  auto staleSurface = identity;
  ++staleSurface.surface.generation;
  EXPECT_EQ(wayland->InspectFinalShutdown(nullptr, staleSurface),
            VulkanWaylandPresentationShutdownStatus::STALE_TARGET);
  VulkanTerminalDeviceTeardownAuthority invalidAuthority;
  EXPECT_EQ(wayland->InspectFinalShutdown(&invalidAuthority, identity),
            VulkanWaylandPresentationShutdownStatus::INVALID_AUTHORITY);

  auto attempt = foundation->Device().EstablishTerminalTeardownAuthority();
  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  ASSERT_TRUE(attempt.authority.has_value());
  ASSERT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN);
  ASSERT_EQ(state.deviceWaitIdleCalls, 1U);
  EXPECT_TRUE(foundation->Device().QueueAuthority().IsClosedForTerminalTeardown());

  EXPECT_EQ(wayland->InspectFinalShutdown(&*attempt.authority, staleSwapchain),
            VulkanWaylandPresentationShutdownStatus::STALE_TARGET);
  EXPECT_EQ(wayland->DestroyForFinalShutdown(*attempt.authority, staleSurface),
            VulkanWaylandPresentationShutdownStatus::STALE_TARGET);
  EXPECT_EQ(state.shutdownEvents, (std::vector<std::string>{"device_idle"}));

  // Device queue idleness does not rewrite the WSI lifecycle or make presented images reusable.
  EXPECT_EQ(lifecycle->State(0), VulkanWaylandImageState::PRESENT_QUEUED);
  EXPECT_EQ(lifecycle->State(1), VulkanWaylandImageState::PRESENT_QUEUED);
  ASSERT_NE(lifecycle->Record(0), nullptr);
  ASSERT_NE(lifecycle->Record(1), nullptr);
  EXPECT_TRUE(lifecycle->Record(0)->completion.IsValid());
  EXPECT_TRUE(lifecycle->Record(1)->completion.IsValid());
  EXPECT_FALSE(wayland->Target().CanDestroy());
  EXPECT_EQ(wayland->InspectFinalShutdown(&*attempt.authority, identity),
            VulkanWaylandPresentationShutdownStatus::PRESENTATION_RELEASE_PENDING);
  EXPECT_EQ(wayland->CommitPresentation(identity.swapchainGeneration + 1),
            VulkanRuntimeWaylandTargetStatus::TERMINAL_TEARDOWN_STARTED);

  state.presentFenceStatus = VK_SUCCESS;
  ASSERT_EQ(lifecycle->ProgressPresentedReleases(*wayland->Target().Swapchain()),
            VulkanWaylandFrameStatus::SUCCESS);
  EXPECT_EQ(lifecycle->State(0), VulkanWaylandImageState::PRESENT_RELEASED);
  EXPECT_EQ(lifecycle->State(1), VulkanWaylandImageState::PRESENT_RELEASED);
  EXPECT_EQ(wayland->InspectFinalShutdown(&*attempt.authority, identity),
            VulkanWaylandPresentationShutdownStatus::TERMINALLY_DESTRUCTIBLE);

  const auto acquisitionsBeforeShutdown = state.acquisitions;
  const auto presentsBeforeShutdown = state.presents;
  EXPECT_EQ(wayland->DestroyForFinalShutdown(*attempt.authority, identity),
            VulkanWaylandPresentationShutdownStatus::DESTROYED);
  EXPECT_EQ(state.acquisitions, acquisitionsBeforeShutdown);
  EXPECT_EQ(state.presents, presentsBeforeShutdown);
  EXPECT_FALSE(wayland->Target().IsReady());
  EXPECT_EQ(wayland->SurfaceOwner(), nullptr);
  EXPECT_EQ(state.surfaceDestroys, 1U);
  EXPECT_EQ(state.shutdownEvents,
            (std::vector<std::string>{"device_idle", "swapchain", "surface"}));

  // The exact terminal operation is idempotently closed; bundle cleanup cannot destroy twice.
  EXPECT_EQ(wayland->DestroyForFinalShutdown(*attempt.authority, identity),
            VulkanWaylandPresentationShutdownStatus::NOT_READY);
  built.bundle.reset();
  EXPECT_EQ(state.surfaceDestroys, 1U);
  const auto deviceDestroyed = std::find(state.shutdownEvents.begin(), state.shutdownEvents.end(),
                                         "device");
  const auto surfaceDestroyed = std::find(state.shutdownEvents.begin(), state.shutdownEvents.end(),
                                          "surface");
  ASSERT_NE(surfaceDestroyed, state.shutdownEvents.end());
  ASSERT_NE(deviceDestroyed, state.shutdownEvents.end());
  EXPECT_LT(surfaceDestroyed, deviceDestroyed);
}

TEST(VulkanWaylandPresentationShutdownTest,
     AcceptedRejectedAndDeviceLostPresentResultsAllHaveTerminalDisposition)
{
  struct PresentCase
  {
    VkResult result;
    VulkanWaylandFrameStatus frameStatus;
    VulkanWaylandImageState imageState;
    VulkanTerminalDeviceTeardownDisposition teardownDisposition;
  };
  constexpr std::array cases{
      PresentCase{VK_SUCCESS, VulkanWaylandFrameStatus::SUCCESS,
                  VulkanWaylandImageState::PRESENT_QUEUED,
                  VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN},
      PresentCase{VK_SUBOPTIMAL_KHR, VulkanWaylandFrameStatus::SUBOPTIMAL,
                  VulkanWaylandImageState::PRESENT_QUEUED,
                  VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN},
      PresentCase{VK_ERROR_OUT_OF_DATE_KHR, VulkanWaylandFrameStatus::OUT_OF_DATE,
                  VulkanWaylandImageState::PRESENT_QUEUED,
                  VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN},
      PresentCase{VK_ERROR_SURFACE_LOST_KHR, VulkanWaylandFrameStatus::SURFACE_LOST,
                  VulkanWaylandImageState::PRESENT_QUEUED,
                  VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN},
      PresentCase{VK_ERROR_DEVICE_LOST, VulkanWaylandFrameStatus::DEVICE_LOST,
                  VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN,
                  VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN},
      PresentCase{VK_ERROR_OUT_OF_HOST_MEMORY, VulkanWaylandFrameStatus::PRESENT_FAILED,
                  VulkanWaylandImageState::SUBMITTED,
                  VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN},
  };

  uint64_t markerValue = 10;
  for (const auto& presentCase : cases)
  {
    TEST::NativeGraphState state;
    state.enableSwapchainMaintenance1 = true;
    state.presentFenceStatus = VK_SUCCESS;
    state.queuePresentResult = presentCase.result;
    if (presentCase.result == VK_ERROR_DEVICE_LOST)
      state.waitDeviceIdleResult = VK_ERROR_DEVICE_LOST;
    auto built = TEST::BuildGuiOnlyRuntime(state, markerValue);
    ASSERT_TRUE(built.Succeeded());
    auto& bundle = *built.bundle;
    auto* const wayland = bundle.WaylandTarget();
    ASSERT_NE(wayland, nullptr);
    ASSERT_EQ(wayland->CommitPresentation(1), VulkanRuntimeWaylandTargetStatus::SUCCESS);
    const auto identity = wayland->Target().Identity();
    auto* const lifecycle = wayland->Target().Lifecycle();

    VulkanWaylandAcquiredImage acquired;
    const auto status = PresentOneImage(bundle, 0, markerValue++, &acquired);
    ASSERT_TRUE(status.has_value());
    EXPECT_EQ(*status, presentCase.frameStatus);
    ASSERT_NE(lifecycle, nullptr);
    EXPECT_EQ(lifecycle->State(0), presentCase.imageState);
    EXPECT_EQ(wayland->InspectFinalShutdown(nullptr, identity),
              VulkanWaylandPresentationShutdownStatus::WAITING_FOR_TERMINAL_DEVICE_AUTHORITY);

    auto attempt = bundle.Foundation()->Device().EstablishTerminalTeardownAuthority();
    ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
    ASSERT_TRUE(attempt.authority.has_value());
    EXPECT_EQ(attempt.authority->Disposition(), presentCase.teardownDisposition);
    if (presentCase.imageState == VulkanWaylandImageState::SUBMITTED)
    {
      ASSERT_EQ(lifecycle->CompleteSubmission(*wayland->Target().Swapchain(), acquired),
                VulkanWaylandFrameStatus::SUCCESS)
          << "a never-enqueued acquired image requires exact swapchain-image release";
      EXPECT_EQ(lifecycle->State(0), VulkanWaylandImageState::FREE);
    }
    else
    {
      ASSERT_EQ(lifecycle->ProgressPresentedReleases(*wayland->Target().Swapchain()),
                VulkanWaylandFrameStatus::SUCCESS)
          << "queued/uncertain native presents require their exact present-fence witness";
      EXPECT_EQ(lifecycle->State(0), VulkanWaylandImageState::PRESENT_RELEASED);
    }
    EXPECT_EQ(wayland->DestroyForFinalShutdown(*attempt.authority, identity),
              VulkanWaylandPresentationShutdownStatus::DESTROYED);
    EXPECT_EQ(state.acquisitions, 1U);
    EXPECT_EQ(state.presents, 1U);
    EXPECT_EQ(state.shutdownEvents,
              (std::vector<std::string>{"device_idle", "swapchain", "surface"}));
  }
}

TEST(VulkanWaylandPresentationShutdownTest,
     AcquireNotReadyOrTimeoutLeavesNoOutstandingApplicationImage)
{
  for (const auto [vkResult, expectedStatus] :
       {std::pair{VK_NOT_READY, VulkanWaylandFrameStatus::NOT_READY},
        std::pair{VK_TIMEOUT, VulkanWaylandFrameStatus::TIMEOUT}})
  {
    TEST::NativeGraphState state;
    state.acquireResult = vkResult;
    auto built = TEST::BuildGuiOnlyRuntime(state);
    ASSERT_TRUE(built.Succeeded());
    auto* const wayland = built.bundle->WaylandTarget();
    ASSERT_NE(wayland, nullptr);
    ASSERT_EQ(wayland->CommitPresentation(1), VulkanRuntimeWaylandTargetStatus::SUCCESS);
    const auto identity = wayland->Target().Identity();
    auto* const lifecycle = wayland->Target().Lifecycle();
    ASSERT_NE(lifecycle, nullptr);

    VulkanWaylandAcquiredImage acquired;
    EXPECT_EQ(lifecycle->Acquire(*wayland->Target().Swapchain(), 0, 0, acquired),
              expectedStatus);
    EXPECT_EQ(lifecycle->State(0), VulkanWaylandImageState::FREE);
    EXPECT_EQ(lifecycle->State(1), VulkanWaylandImageState::FREE);
    EXPECT_EQ(wayland->InspectFinalShutdown(nullptr, identity),
              VulkanWaylandPresentationShutdownStatus::NORMALLY_RETIRABLE);
    EXPECT_EQ(state.acquisitions, 1U);
    EXPECT_EQ(state.presents, 0U);
  }
}
} // namespace
