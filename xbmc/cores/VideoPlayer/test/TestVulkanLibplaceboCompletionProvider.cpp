/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboCompletionProvider.h"

#include <cstdint>
#include <memory>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x11);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x22);
const VkSemaphore Semaphore = reinterpret_cast<VkSemaphore>(0x33);
const pl_gpu Gpu = reinterpret_cast<pl_gpu>(0x44);

GraphicsExecutionContextIdentity Context(uint64_t generation = 7)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{9}, generation};
}

LibplaceboExecutionDomain Domain(uint64_t generation = 5)
{
  return {LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE, generation};
}

RendererWorkIdentity Work(uint64_t generation)
{
  return {{0, 1}, PresentationResourceLease::Primary({0, generation}), generation};
}

bool ValidReceipt(void*, const RendererCompletionReservation&) noexcept
{
  return true;
}

LibplaceboPostRenderReceipt Receipt()
{
  return {reinterpret_cast<void*>(0x55), ValidReceipt};
}

struct Observation
{
  std::vector<int> order;
  VkResult submitResult{VK_SUCCESS};
  VkResult queryResult{VK_SUCCESS};
  uint64_t counter{};
  uint64_t lastSignal{};
  int destroyCalls{};
};

Observation* g_observation{};

void Flush(pl_gpu)
{
  g_observation->order.push_back(1);
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice,
                                               const VkSemaphoreCreateInfo*,
                                               const VkAllocationCallbacks*,
                                               VkSemaphore* semaphore)
{
  *semaphore = Semaphore;
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*)
{
  ++g_observation->destroyCalls;
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue, uint32_t, const VkSubmitInfo* info, VkFence)
{
  g_observation->order.push_back(3);
  const auto* timeline = static_cast<const VkTimelineSemaphoreSubmitInfo*>(info->pNext);
  g_observation->lastSignal = timeline->pSignalSemaphoreValues[0];
  return g_observation->submitResult;
}

VKAPI_ATTR VkResult VKAPI_CALL GetCounter(VkDevice, VkSemaphore, uint64_t* value)
{
  g_observation->order.push_back(2);
  *value = g_observation->counter;
  return g_observation->queryResult;
}

VulkanCompletionApi AuthorityApi()
{
  return {CreateSemaphore, DestroySemaphore, QueueSubmit, GetCounter};
}

struct VulkanLibplaceboCompletionProviderTest : testing::Test
{
  Observation observation;
  std::unique_ptr<VulkanQueueAuthority> queueAuthority;
  std::unique_ptr<VulkanCompletionAuthority> authority;

  void SetUp() override
  {
    g_observation = &observation;
    queueAuthority = std::make_unique<VulkanQueueAuthority>(
        Context(), std::vector<VulkanQueueAuthority::QueueBinding>{{{3, 0}, Queue}});
  }
  void TearDown() override
  {
    // The authority destructor invokes the fixture's injected DestroySemaphore callback.
    // Keep its observation context alive until that owned Vulkan state is shut down.
    authority.reset();
    g_observation = nullptr;
  }

  std::unique_ptr<VulkanCompletionAuthority> MakeAuthority()
  {
    auto authority = std::make_unique<VulkanCompletionAuthority>(Device, *queueAuthority, Context(),
                                                                 VulkanQueueCoordinate{3, 0},
                                                                 UINT64_MAX, AuthorityApi());
    EXPECT_EQ(authority->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
    return authority;
  }

  VulkanLibplaceboCompletionProvider MakeProvider(uint32_t capacity = 4)
  {
    authority = MakeAuthority();
    return VulkanLibplaceboCompletionProvider{Gpu,      *authority, Context(),
                                              Domain(), capacity,        {Flush}};
  }
};
TEST_F(VulkanLibplaceboCompletionProviderTest, ReserveDoesNotTouchVulkan)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_TRUE(result.IsAccepted());
  EXPECT_TRUE(observation.order.empty());
}

TEST_F(VulkanLibplaceboCompletionProviderTest, AttachIssuesMarkerAfterReceipt)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_TRUE(result.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  ASSERT_EQ(observation.order.size(), 2U);
  EXPECT_EQ(observation.order, (std::vector<int>{2, 3}));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, AttachSuccessCreatesPendingEvidence)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(provider.Snapshot().attachedPending, 1U);
  const auto poll = provider.Poll(Context(), Domain());
  ASSERT_EQ(poll.results.size(), 1U);
  EXPECT_EQ(poll.results.front().reservation, result.reservation);
  EXPECT_EQ(poll.results.front().disposition, RendererCompletionPollDisposition::PENDING);
}

TEST_F(VulkanLibplaceboCompletionProviderTest, AttachWithoutPostRenderReceiptIsRejected)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_TRUE(result.IsAccepted());
  EXPECT_EQ(provider.AttachAfterIssue(result.reservation),
            RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE);
  EXPECT_EQ(provider.Snapshot().contained, 1U);
}

TEST_F(VulkanLibplaceboCompletionProviderTest, PollCompleteAndRemoveDropsRecordOnly)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  observation.counter = 1;
  ASSERT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::COMPLETE);
  ASSERT_EQ(provider.RemoveTerminal(result.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(provider.Snapshot().activeReservations, 0U);
  EXPECT_EQ(observation.destroyCalls, 0);
}

TEST_F(VulkanLibplaceboCompletionProviderTest, QueryFailureNeverCompletes)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  observation.queryResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::BACKEND_LOST);
}

TEST_F(VulkanLibplaceboCompletionProviderTest, MarkerFailureFailsClosedWithoutToken)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  observation.submitResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::BACKEND_LOST);
  EXPECT_EQ(provider.Snapshot().contained, 1U);
  EXPECT_TRUE(provider.Poll(Context(), Domain()).results.front().disposition ==
              RendererCompletionPollDisposition::BACKEND_LOST);
}

TEST_F(VulkanLibplaceboCompletionProviderTest, MultipleWorkItemsUseMonotonicMarkers)
{
  auto provider = MakeProvider(4);
  const auto first = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_EQ(provider.AttachAfterIssue(first.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  const auto second = provider.Reserve(RendererCompletionKey::Render(Work(2)), Context(), Domain());
  ASSERT_EQ(provider.AttachAfterIssue(second.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(observation.lastSignal, 2U);
}

TEST_F(VulkanLibplaceboCompletionProviderTest, WrongGenerationNeverCompletes)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  EXPECT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(provider.Poll(Context(8), Domain()).status,
            RendererCompletionProviderStatus::STALE_CONTEXT);
}

TEST_F(VulkanLibplaceboCompletionProviderTest, PendingDependencyIsExactAndNotTerminalEvidence)
{
  auto provider = MakeProvider();
  const auto first = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  const auto second = provider.Reserve(RendererCompletionKey::Render(Work(2)), Context(), Domain());
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_FALSE(provider.ObservePendingCompletion(first.reservation));
  ASSERT_EQ(provider.AttachAfterIssue(first.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  const auto pending = provider.ObservePendingCompletion(first.reservation);
  ASSERT_TRUE(pending);
  EXPECT_TRUE(pending->IsValid());
  EXPECT_EQ(pending->Token().timelineValue, 1U);
  EXPECT_EQ(pending->Token().semaphore, authority->Semaphore());
  EXPECT_FALSE(provider.CompletionToken(first.reservation));
  EXPECT_FALSE(provider.ObservePendingCompletion(second.reservation));
  auto stale = first.reservation;
  ++stale.reservationGeneration;
  EXPECT_FALSE(provider.ObservePendingCompletion(stale));
  observation.counter = 1;
  // A GPU signal does not itself reconcile the provider record.
  EXPECT_EQ(provider.ObservePendingCompletion(first.reservation), pending);
  EXPECT_FALSE(provider.CompletionToken(first.reservation));
  ASSERT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::COMPLETE);
  EXPECT_FALSE(provider.ObservePendingCompletion(first.reservation));
  EXPECT_EQ(provider.CompletionToken(first.reservation), std::optional{pending->Token()});
  ASSERT_EQ(provider.RemoveTerminal(first.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_FALSE(provider.ObservePendingCompletion(first.reservation));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, ObservePendingRenderWorkUsesExactAcceptedRecord)
{
  auto provider = MakeProvider();
  const auto first = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  const auto second = provider.Reserve(RendererCompletionKey::Render(Work(2)), Context(), Domain());
  ASSERT_TRUE(first.IsAccepted());
  ASSERT_TRUE(second.IsAccepted());
  EXPECT_FALSE(provider.ObservePendingRenderCompletion(Work(1)));
  ASSERT_EQ(provider.AttachAfterIssue(first.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  const auto pending = provider.ObservePendingCompletion(first.reservation);
  ASSERT_TRUE(pending);
  EXPECT_EQ(provider.ObservePendingRenderCompletion(Work(1)), pending);
  EXPECT_FALSE(provider.ObservePendingRenderCompletion(Work(2)));
  EXPECT_FALSE(provider.ObservePendingRenderCompletion(Work(3)));
  observation.counter = pending->Token().timelineValue;
  EXPECT_EQ(provider.ObservePendingRenderCompletion(Work(1)), pending);
  EXPECT_FALSE(provider.CompletionToken(first.reservation));
  ASSERT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::COMPLETE);
  EXPECT_FALSE(provider.ObservePendingRenderCompletion(Work(1)));
  ASSERT_EQ(provider.RemoveTerminal(first.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_FALSE(provider.ObservePendingRenderCompletion(Work(1)));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, SolePendingRenderProbePreservesCompletionAuthority)
{
  auto provider = MakeProvider();
  const auto first = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_TRUE(first.IsAccepted());
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
  ASSERT_EQ(provider.AttachAfterIssue(first.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  const auto pending = provider.ObservePendingCompletion(first.reservation);
  ASSERT_TRUE(pending);
  EXPECT_TRUE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(2), Context(), Domain()));
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(8), Domain()));
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain(6)));
  const auto other = provider.Reserve(RendererCompletionKey::Render(Work(2)), Context(), Domain());
  ASSERT_TRUE(other.IsAccepted());
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
  ASSERT_EQ(provider.CancelPreIssue(other.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_TRUE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
  observation.queryResult = VK_ERROR_UNKNOWN;
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
  observation.queryResult = VK_SUCCESS;
  EXPECT_EQ(provider.ObservePendingCompletion(first.reservation), pending);
  EXPECT_FALSE(provider.CompletionToken(first.reservation));
  observation.counter = pending->Token().timelineValue;
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
  EXPECT_FALSE(provider.CompletionToken(first.reservation));
  ASSERT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::COMPLETE);
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
  EXPECT_EQ(provider.CompletionToken(first.reservation), std::optional{pending->Token()});
  ASSERT_EQ(provider.RemoveTerminal(first.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, PendingDependencyNotExposedForContainedIssue)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_TRUE(result.IsAccepted());
  observation.submitResult = VK_ERROR_DEVICE_LOST;
  ASSERT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::BACKEND_LOST);
  EXPECT_FALSE(provider.ObservePendingCompletion(result.reservation));
  EXPECT_FALSE(provider.IsSoleRenderCompletionPending(Work(1), Context(), Domain()));
  EXPECT_FALSE(provider.CompletionToken(result.reservation));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, NoWaitOrIdleApi)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  EXPECT_EQ(observation.order, (std::vector<int>{2, 3}));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, AcceptedDependenciesRemainDistinctWhilePending)
{
  auto provider = MakeProvider(4);
  std::vector<RendererCompletionReservation> reservations;
  for (uint64_t i = 1; i <= 4; ++i)
  {
    const auto result = provider.Reserve(RendererCompletionKey::Render(Work(i)), Context(), Domain());
    ASSERT_TRUE(result.IsAccepted());
    EXPECT_FALSE(provider.AcceptedCompletionDependency(result.reservation));
    ASSERT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
              RendererCompletionProviderStatus::SUCCESS);
    reservations.push_back(result.reservation);
    const auto dependency = provider.AcceptedCompletionDependency(result.reservation);
    ASSERT_TRUE(dependency && dependency->IsValid());
    EXPECT_EQ(dependency->Token().timelineValue, i);
    EXPECT_EQ(dependency->Token().executionContext, Context());
    EXPECT_EQ(dependency->Token().semaphore, Semaphore);
    EXPECT_FALSE(provider.CompletionToken(result.reservation));
  }
  EXPECT_EQ(observation.order, (std::vector<int>{2, 3, 2, 3, 2, 3, 2, 3}));
  for (uint64_t i = 1; i <= 4; ++i)
  {
    const auto dependency = provider.AcceptedCompletionDependency(reservations[i - 1]);
    ASSERT_TRUE(dependency);
    EXPECT_EQ(dependency->Token().timelineValue, i);
  }
  observation.counter = 2;
  ASSERT_EQ(provider.Poll(Context(), Domain()).results.size(), 4U);
  for (uint64_t i = 1; i <= 4; ++i)
  {
    const auto dependency = provider.AcceptedCompletionDependency(reservations[i - 1]);
    ASSERT_TRUE(dependency);
    const auto complete = provider.CompletionToken(reservations[i - 1]);
    EXPECT_EQ(complete.has_value(), i <= 2);
    if (complete)
    {
      EXPECT_EQ(*complete, dependency->Token());
    }
  }
  ASSERT_EQ(provider.RemoveTerminal(reservations.front()), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_FALSE(provider.AcceptedCompletionDependency(reservations.front()));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, AcceptedDependencyRejectsUnissuedAndFailedWork)
{
  auto provider = MakeProvider(4);
  const auto cancelled = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_TRUE(cancelled.IsAccepted());
  ASSERT_EQ(provider.CancelPreIssue(cancelled.reservation), RendererCompletionProviderStatus::SUCCESS);
  EXPECT_FALSE(provider.AcceptedCompletionDependency(cancelled.reservation));

  const auto missing = provider.Reserve(RendererCompletionKey::Render(Work(2)), Context(), Domain());
  ASSERT_TRUE(missing.IsAccepted());
  EXPECT_EQ(provider.AttachAfterIssue(missing.reservation),
            RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE);
  EXPECT_FALSE(provider.AcceptedCompletionDependency(missing.reservation));

  const auto failed = provider.Reserve(RendererCompletionKey::Render(Work(3)), Context(), Domain());
  ASSERT_TRUE(failed.IsAccepted());
  observation.submitResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(provider.AttachAfterIssue(failed.reservation, Receipt()),
            RendererCompletionProviderStatus::BACKEND_LOST);
  EXPECT_FALSE(provider.AcceptedCompletionDependency(failed.reservation));
  EXPECT_FALSE(provider.CompletionToken(failed.reservation));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, AcceptedDependencyRejectsStaleAndContainedEvidence)
{
  auto provider = MakeProvider();
  const auto result = provider.Reserve(RendererCompletionKey::Render(Work(1)), Context(), Domain());
  ASSERT_TRUE(result.IsAccepted());
  ASSERT_EQ(provider.AttachAfterIssue(result.reservation, Receipt()),
            RendererCompletionProviderStatus::SUCCESS);
  ASSERT_TRUE(provider.AcceptedCompletionDependency(result.reservation));
  auto stale = result.reservation;
  stale.executionContext = Context(8);
  EXPECT_FALSE(provider.AcceptedCompletionDependency(stale));
  stale = result.reservation;
  stale.executionDomain = Domain(6);
  EXPECT_FALSE(provider.AcceptedCompletionDependency(stale));
  stale = result.reservation;
  ++stale.reservationGeneration;
  EXPECT_FALSE(provider.AcceptedCompletionDependency(stale));
  observation.queryResult = VK_ERROR_DEVICE_LOST;
  ASSERT_EQ(provider.Poll(Context(), Domain()).results.front().disposition,
            RendererCompletionPollDisposition::BACKEND_LOST);
  EXPECT_FALSE(provider.AcceptedCompletionDependency(result.reservation));
  EXPECT_FALSE(provider.CompletionToken(result.reservation));
}

TEST_F(VulkanLibplaceboCompletionProviderTest, FailedMarkerClearsPreviouslyAcceptedDependency)
{
  auto provider = MakeProvider();
  VulkanGpuCompletionDependency dependency;
  ASSERT_EQ(authority->IssueMarkerWithDependency(dependency), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_TRUE(dependency.IsValid());
  observation.submitResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(authority->IssueMarkerWithDependency(dependency), VulkanCompletionIssueStatus::DEVICE_LOST);
  EXPECT_FALSE(dependency.IsValid());
}

} // namespace
