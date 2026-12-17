#include "application/ApplicationWakeSignal.h"
#include "rendering/vulkan/VulkanCompletionAuthority.h"
#include "rendering/vulkan/VulkanDeferredRetirement.h"

#include <array>
#include <barrier>
#include <chrono>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x31);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x41);
const VkSemaphore Semaphore = reinterpret_cast<VkSemaphore>(0x51);

GraphicsExecutionContextIdentity Identity(uint64_t generation = 19)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

struct FakeState
{
  VkSemaphoreCreateInfo semaphoreInfo{};
  VkSemaphoreTypeCreateInfo timelineInfo{};
  VkSubmitInfo submitInfo{};
  VkTimelineSemaphoreSubmitInfo timelineSubmitInfo{};
  VkSemaphoreWaitInfo waitInfo{};
  VkSemaphore signalSemaphore{};
  VkSemaphore waitedSemaphore{};
  uint64_t signalValue{};
  VulkanCompletionWaits submittedWaits{};
  std::vector<uint64_t> submittedValues;
  uint64_t waitedValue{};
  uint64_t waitTimeout{};
  uint64_t counter{};
  VkResult createResult{VK_SUCCESS};
  VkResult submitResult{VK_SUCCESS};
  VkResult queryResult{VK_SUCCESS};
  VkResult waitResult{VK_SUCCESS};
  int createCalls{};
  int destroyCalls{};
  int submitCalls{};
  int queryCalls{};
  int waitCalls{};
  bool submitSawQueue{};
};

struct RetirementProbe final : VulkanDeferredRetirementItem
{
  explicit RetirementProbe(int& destroyed, int& abandoned) noexcept
    : destroyed(destroyed), abandoned(abandoned)
  {
  }
  ~RetirementProbe() override { ++destroyed; }
  void AbandonForDeviceTeardown() noexcept override { ++abandoned; }
  int& destroyed;
  int& abandoned;
};

struct HostRetirementProbe final : VulkanDeferredRetirementItem
{
  HostRetirementProbe(bool& ready, int& attempts, int& destroyed, int& abandoned) noexcept
    : ready(ready), attempts(attempts), destroyed(destroyed), abandoned(abandoned)
  {
  }
  ~HostRetirementProbe() override { ++destroyed; }
  bool PrepareForDestruction() noexcept override
  {
    ++attempts;
    return ready;
  }
  void AbandonForDeviceTeardown() noexcept override { ++abandoned; }
  bool& ready;
  int& attempts;
  int& destroyed;
  int& abandoned;
};

FakeState* g_state{};

VKAPI_ATTR VkResult VKAPI_CALL FakeCreateSemaphore(VkDevice,
                                                    const VkSemaphoreCreateInfo* info,
                                                    const VkAllocationCallbacks*,
                                                    VkSemaphore* semaphore)
{
  ++g_state->createCalls;
  g_state->timelineInfo = *static_cast<const VkSemaphoreTypeCreateInfo*>(info->pNext);
  g_state->semaphoreInfo = *info;
  g_state->semaphoreInfo.pNext = &g_state->timelineInfo;
  *semaphore = Semaphore;
  return g_state->createResult;
}

VKAPI_ATTR void VKAPI_CALL FakeDestroySemaphore(VkDevice,
                                                 VkSemaphore,
                                                 const VkAllocationCallbacks*)
{
  ++g_state->destroyCalls;
}

VKAPI_ATTR VkResult VKAPI_CALL FakeQueueSubmit(VkQueue queue,
                                               uint32_t count,
                                               const VkSubmitInfo* info,
                                               VkFence)
{
  ++g_state->submitCalls;
  g_state->submitSawQueue = queue == Queue && count == 1;
  g_state->submitInfo = *info;
  g_state->timelineSubmitInfo =
      *static_cast<const VkTimelineSemaphoreSubmitInfo*>(info->pNext);
  g_state->submittedWaits = {};
  for (uint32_t i = 0; i < info->waitSemaphoreCount && i < g_state->submittedWaits.size(); ++i)
    g_state->submittedWaits[i] = {info->pWaitSemaphores[i],
                                  g_state->timelineSubmitInfo.pWaitSemaphoreValues[i]};
  g_state->signalSemaphore = info->pSignalSemaphores[0];
  g_state->signalValue = g_state->timelineSubmitInfo.pSignalSemaphoreValues[0];
  g_state->submittedValues.push_back(g_state->signalValue);
  return g_state->submitResult;
}

VKAPI_ATTR VkResult VKAPI_CALL FakeGetCounter(VkDevice,
                                               VkSemaphore,
                                               uint64_t* value)
{
  ++g_state->queryCalls;
  *value = g_state->counter;
  return g_state->queryResult;
}

VKAPI_ATTR VkResult VKAPI_CALL FakeWaitSemaphores(VkDevice,
                                                   const VkSemaphoreWaitInfo* info,
                                                   uint64_t timeout)
{
  ++g_state->waitCalls;
  g_state->waitInfo = *info;
  g_state->waitedSemaphore = info->semaphoreCount == 1 ? info->pSemaphores[0] : VK_NULL_HANDLE;
  g_state->waitedValue = info->semaphoreCount == 1 ? info->pValues[0] : 0;
  g_state->waitTimeout = timeout;
  return g_state->waitResult;
}

VulkanCompletionApi Api()
{
  return {FakeCreateSemaphore, FakeDestroySemaphore, FakeQueueSubmit, FakeGetCounter,
          FakeWaitSemaphores};
}

class VulkanCompletionAuthorityTest : public testing::Test
{
protected:
  FakeState state;
  std::unique_ptr<VulkanQueueAuthority> authority;

  void SetUp() override
  {
    g_state = &state;
    authority = std::make_unique<VulkanQueueAuthority>(
        Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{{3, 0}, Queue}}});
  }
  void TearDown() override { g_state = nullptr; }

  std::unique_ptr<VulkanCompletionAuthority> Make(uint64_t generation = 19,
                                                 uint64_t limit = UINT64_MAX)
  {
    return std::make_unique<VulkanCompletionAuthority>(Device, *authority, Identity(generation),
                                                       VulkanQueueCoordinate{3, 0}, limit, Api());
  }
};
} // namespace

TEST_F(VulkanCompletionAuthorityTest, CreateTimelineSemaphore)
{
  auto completion = Make();
  EXPECT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  EXPECT_EQ(state.createCalls, 1);
  EXPECT_EQ(state.semaphoreInfo.sType, VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO);
  EXPECT_EQ(state.semaphoreInfo.pNext, &state.timelineInfo);
  EXPECT_EQ(state.timelineInfo.sType, VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO);
  EXPECT_EQ(state.timelineInfo.semaphoreType, VK_SEMAPHORE_TYPE_TIMELINE);
  EXPECT_EQ(state.timelineInfo.initialValue, 0U);
}

TEST_F(VulkanCompletionAuthorityTest, DeferredRetirementWaitsForExactCompletion)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  VulkanDeferredRetirement retirement(*completion);
  int destroyed{};
  int abandoned{};
  ASSERT_TRUE(retirement.Retire(token, std::make_unique<RetirementProbe>(destroyed, abandoned)));

  retirement.Poll();
  EXPECT_EQ(retirement.PendingCount(), 1U);
  EXPECT_EQ(destroyed, 0);
  EXPECT_EQ(abandoned, 0);

  state.counter = token.timelineValue;
  retirement.Poll();
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(destroyed, 1);
  EXPECT_EQ(abandoned, 0);
}

TEST_F(VulkanCompletionAuthorityTest, DeferredRetirementRequiresHostReadinessAfterGpuCompletion)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken first, second;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(second), VulkanCompletionIssueStatus::SUCCESS);
  bool ready = false;
  int attempts{}, destroyed{}, abandoned{}, ordinaryDestroyed{};
  VulkanDeferredRetirement retirement(*completion);
  ASSERT_TRUE(retirement.Retire(first, std::make_unique<HostRetirementProbe>(
                                          ready, attempts, destroyed, abandoned)));
  ASSERT_TRUE(retirement.Retire(second,
                                std::make_unique<RetirementProbe>(ordinaryDestroyed, abandoned)));
  retirement.Poll();
  EXPECT_EQ(attempts, 0);
  state.counter = second.timelineValue;
  state.queryResult = VK_ERROR_DEVICE_LOST;
  retirement.Poll();
  EXPECT_EQ(attempts, 0);
  state.queryResult = VK_SUCCESS;
  state.queryCalls = 0;
  retirement.Poll();
  EXPECT_EQ(state.queryCalls, 1);
  EXPECT_EQ(attempts, 1);
  EXPECT_EQ(destroyed, 0);
  EXPECT_EQ(ordinaryDestroyed, 1);
  EXPECT_EQ(retirement.PendingCount(), 1U);
  ready = true;
  retirement.Poll();
  EXPECT_EQ(attempts, 2);
  EXPECT_EQ(destroyed, 1);
  EXPECT_EQ(abandoned, 0);
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(state.waitCalls, 0);
  EXPECT_EQ(state.submitCalls, 2);
}

TEST_F(VulkanCompletionAuthorityTest, DeferredRetirementRejectedAdmissionPreservesOwner)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  auto foreign = token;
  foreign.executionContext = Identity(20);
  bool ready = true;
  int attempts{}, destroyed{}, abandoned{};
  VulkanDeferredRetirement retirement(*completion);
  std::unique_ptr<VulkanDeferredRetirementItem> item =
      std::make_unique<HostRetirementProbe>(ready, attempts, destroyed, abandoned);
  const auto* original = item.get();
  EXPECT_FALSE(retirement.TryAdmit(VulkanCompletionToken{}, item));
  EXPECT_FALSE(retirement.TryAdmit(foreign, item));
  EXPECT_EQ(item.get(), original);
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(attempts, 0);
  EXPECT_EQ(destroyed, 0);
  EXPECT_EQ(abandoned, 0);

  // Explicit containment is not a successful admission of the foreign marker.
  ASSERT_TRUE(retirement.TryAdmit(std::nullopt, item));
  EXPECT_FALSE(item);
  state.counter = token.timelineValue;
  state.queryCalls = 0;
  retirement.Poll();
  EXPECT_EQ(state.queryCalls, 0);
  EXPECT_EQ(attempts, 0);
  EXPECT_EQ(retirement.PendingCount(), 1U);
  retirement.AbandonForDeviceTeardown();
  EXPECT_EQ(abandoned, 1);
  EXPECT_EQ(destroyed, 1);
}

TEST_F(VulkanCompletionAuthorityTest, DeferredRetirementAdmittedOwnerMovesExactlyOnce)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  int destroyed{}, abandoned{};
  VulkanDeferredRetirement retirement(*completion);
  std::unique_ptr<VulkanDeferredRetirementItem> item =
      std::make_unique<RetirementProbe>(destroyed, abandoned);
  ASSERT_TRUE(retirement.TryAdmit(token, item));
  EXPECT_FALSE(item);
  EXPECT_FALSE(retirement.TryAdmit(token, item));
  EXPECT_EQ(retirement.PendingCount(), 1U);
  retirement.Poll();
  EXPECT_EQ(destroyed, 0);
  state.counter = token.timelineValue;
  retirement.Poll();
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(destroyed, 1);
  EXPECT_EQ(abandoned, 0);
}

TEST_F(VulkanCompletionAuthorityTest, DeferredRetirementConsumingRejectionDisarmsOwner)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  auto foreign = token;
  foreign.executionContext = Identity(20);
  bool ready = true;
  int attempts{}, destroyed{}, abandoned{};
  VulkanDeferredRetirement retirement(*completion);
  EXPECT_FALSE(retirement.Retire(foreign, std::make_unique<HostRetirementProbe>(
                                             ready, attempts, destroyed, abandoned)));
  EXPECT_FALSE(retirement.Retire(VulkanCompletionToken{},
                                 std::make_unique<HostRetirementProbe>(
                                     ready, attempts, destroyed, abandoned)));
  EXPECT_EQ(attempts, 0);
  EXPECT_EQ(abandoned, 2);
  EXPECT_EQ(destroyed, 2);
  EXPECT_EQ(retirement.PendingCount(), 0U);
}

TEST_F(VulkanCompletionAuthorityTest, DeferredRetirementSharesOneTimelineObservation)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken first, second, third;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(second), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(third), VulkanCompletionIssueStatus::SUCCESS);
  int destroyed{};
  int abandoned{};
  VulkanDeferredRetirement retirement(*completion);
  ASSERT_TRUE(retirement.RetainWithoutCompletion(
      std::make_unique<RetirementProbe>(destroyed, abandoned)));
  // The first sampled token is pending; lower, completed tokens follow it.
  for (const auto& token : {third, first, second})
    ASSERT_TRUE(retirement.Retire(token, std::make_unique<RetirementProbe>(destroyed, abandoned)));

  state.queryCalls = 0;
  state.counter = second.timelineValue;
  retirement.Poll();
  EXPECT_EQ(state.queryCalls, 1);
  EXPECT_EQ(retirement.PendingCount(), 2U);
  EXPECT_EQ(destroyed, 2);
  EXPECT_EQ(abandoned, 0);

  state.counter = third.timelineValue;
  retirement.Poll();
  EXPECT_EQ(state.queryCalls, 2);
  EXPECT_EQ(retirement.PendingCount(), 1U);
  EXPECT_EQ(destroyed, 3);
  retirement.Poll();
  EXPECT_EQ(state.queryCalls, 2); // Unmarked resources cannot use a timeline observation.
  EXPECT_EQ(destroyed, 3);
  retirement.AbandonForDeviceTeardown();
  EXPECT_EQ(abandoned, 1);
  EXPECT_EQ(destroyed, 4);
}

TEST_F(VulkanCompletionAuthorityTest, DeferredRetirementQueryFailureDoesNotProveCompletion)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken first, second;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(second), VulkanCompletionIssueStatus::SUCCESS);
  int destroyed{};
  int abandoned{};
  VulkanDeferredRetirement retirement(*completion);
  for (const auto& token : {first, second})
    ASSERT_TRUE(retirement.Retire(token, std::make_unique<RetirementProbe>(destroyed, abandoned)));

  state.counter = second.timelineValue;
  for (const auto error : {VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_DEVICE_LOST})
  {
    state.queryResult = error;
    retirement.Poll();
    EXPECT_EQ(retirement.PendingCount(), 2U);
    EXPECT_EQ(destroyed, 0);
  }

  state.queryResult = VK_SUCCESS;
  state.queryCalls = 0;
  retirement.Poll();
  EXPECT_EQ(state.queryCalls, 1);
  EXPECT_EQ(retirement.PendingCount(), 0U);
  EXPECT_EQ(destroyed, 2);
  EXPECT_EQ(abandoned, 0);
}

TEST_F(VulkanCompletionAuthorityTest, DeferredRetirementRejectsReplacedCompletionDomain)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken oldToken;
  ASSERT_EQ(completion->IssueMarker(oldToken), VulkanCompletionIssueStatus::SUCCESS);
  int destroyed{};
  int abandoned{};
  VulkanQueueAuthority replacementQueue(
      Identity(20), std::vector<VulkanQueueAuthority::QueueBinding>{{{{3, 0}, Queue}}});
  VulkanDeferredRetirement retirement(*completion);
  ASSERT_TRUE(retirement.Retire(oldToken, std::make_unique<RetirementProbe>(destroyed, abandoned)));

  // The fake API deliberately reuses the semaphore handle in a new domain.
  *completion = VulkanCompletionAuthority(Device, replacementQueue, Identity(20),
                                           VulkanQueueCoordinate{3, 0}, UINT64_MAX, Api());
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken newToken;
  ASSERT_EQ(completion->IssueMarker(newToken), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_TRUE(retirement.Retire(newToken, std::make_unique<RetirementProbe>(destroyed, abandoned)));
  state.counter = newToken.timelineValue;
  state.queryCalls = 0;
  retirement.Poll();
  EXPECT_EQ(state.queryCalls, 1);
  EXPECT_EQ(retirement.PendingCount(), 1U);
  EXPECT_EQ(destroyed, 1);
  retirement.AbandonForDeviceTeardown();
  EXPECT_EQ(abandoned, 1);
}

TEST_F(VulkanCompletionAuthorityTest, DeviceTeardownAbandonsRetiredResources)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  int destroyed{};
  int abandoned{};
  {
    VulkanDeferredRetirement retirement(*completion);
    ASSERT_TRUE(retirement.Retire(token, std::make_unique<RetirementProbe>(destroyed, abandoned)));
  }
  EXPECT_EQ(destroyed, 1);
  EXPECT_EQ(abandoned, 1);
}

TEST_F(VulkanCompletionAuthorityTest, ExactExecutionIdentity)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  EXPECT_EQ(completion->ExecutionContext(), authority->ExecutionContext());
}

TEST_F(VulkanCompletionAuthorityTest, StoresExactTimelineDifferenceLimit)
{
  auto completion = Make(19, 37);
  EXPECT_EQ(completion->MaxTimelineSemaphoreValueDifference(), 37U);
}

TEST_F(VulkanCompletionAuthorityTest, GraphicsQueueCoordinate)
{
  auto completion = Make();
  EXPECT_EQ(completion->QueueCoordinate(), (VulkanQueueCoordinate{3, 0}));
  EXPECT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
}

TEST_F(VulkanCompletionAuthorityTest, ProgressWaitObservationUsesItsExistingCounterQuery)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  state.counter = 12;
  VulkanCompletionProgressObservation observation;
  EXPECT_EQ(completion->WaitForProgress(5000, &observation),
            VulkanCompletionPollStatus::COMPLETE);
  EXPECT_EQ(state.queryCalls, 1);
  EXPECT_EQ(state.waitCalls, 1);
  EXPECT_EQ(state.waitedValue, 13);
  EXPECT_TRUE(observation.counterObserved);
  EXPECT_TRUE(observation.waitIssued);
  EXPECT_EQ(observation.counterAtEntry, 12);
  EXPECT_EQ(observation.awaitedCounter, 13);

  state.waitResult = VK_TIMEOUT;
  state.counter = 31;
  EXPECT_EQ(completion->WaitForProgress(7000, &observation),
            VulkanCompletionPollStatus::PENDING);
  EXPECT_EQ(state.queryCalls, 2);
  EXPECT_EQ(state.waitCalls, 2);
  EXPECT_EQ(observation.counterAtEntry, 31);
  EXPECT_EQ(observation.awaitedCounter, 32);
  EXPECT_TRUE(observation.waitIssued);
}

TEST_F(VulkanCompletionAuthorityTest, MarkerSubmitZeroCommandBuffers)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(state.submitInfo.commandBufferCount, 0U);
  EXPECT_EQ(state.submitInfo.signalSemaphoreCount, 1U);
}

TEST_F(VulkanCompletionAuthorityTest, JoinedMarkerWaitsForBothExactOwnershipReturns)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  const VulkanCompletionWaits waits{{{reinterpret_cast<VkSemaphore>(0x61), 4},
                                      {reinterpret_cast<VkSemaphore>(0x71), 9}}};
  VulkanGpuCompletionDependency dependency;
  ASSERT_EQ(completion->IssueMarkerAfterWaits(dependency, waits),
            VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(state.submitCalls, 1);
  EXPECT_EQ(state.submitInfo.waitSemaphoreCount, 2U);
  EXPECT_EQ(state.timelineSubmitInfo.waitSemaphoreValueCount, 2U);
  EXPECT_EQ(state.submittedWaits, waits);
  EXPECT_TRUE(dependency.WaitsFor(waits[0]));
  EXPECT_TRUE(dependency.WaitsFor(waits[1]));
  EXPECT_FALSE(dependency.WaitsFor({waits[0].semaphore, 3}));
  EXPECT_EQ(state.waitCalls, 0);
  EXPECT_EQ(state.queryCalls, 1);

  VulkanGpuCompletionDependency invalid;
  EXPECT_EQ(completion->IssueMarkerAfterWaits(invalid, {{waits[0], waits[0]}}),
            VulkanCompletionIssueStatus::INVALID_AUTHORITY);
  EXPECT_FALSE(invalid.IsValid());
  EXPECT_EQ(state.submitCalls, 1);
  state.submitResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(completion->IssueMarkerAfterWaits(invalid, waits),
            VulkanCompletionIssueStatus::DEVICE_LOST);
  EXPECT_FALSE(invalid.IsValid());
  EXPECT_FALSE(invalid.WaitsFor(waits[0]));
}

TEST_F(VulkanCompletionAuthorityTest, TimelineValueOne)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(token.timelineValue, 1U);
}

TEST_F(VulkanCompletionAuthorityTest, TimelineWindowBelowLimitSucceeds)
{
  auto completion = Make(19, 2);
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  state.counter = 0;
  VulkanCompletionToken token;
  EXPECT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(state.submitCalls, 1);
}

TEST_F(VulkanCompletionAuthorityTest, TimelineWindowAtLimitSucceeds)
{
  auto completion = Make(19, 1);
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  state.counter = 0;
  VulkanCompletionToken first;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  state.counter = 1;
  VulkanCompletionToken second;
  EXPECT_EQ(completion->IssueMarker(second), VulkanCompletionIssueStatus::SUCCESS);
}

TEST_F(VulkanCompletionAuthorityTest, TimelineWindowExceededBeforeSubmit)
{
  auto completion = Make(19, 1);
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  state.counter = 0;
  VulkanCompletionToken first;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  state.counter = 0;
  VulkanCompletionToken second;
  EXPECT_EQ(completion->IssueMarker(second), VulkanCompletionIssueStatus::TIMELINE_WINDOW_EXCEEDED);
  EXPECT_EQ(state.submitCalls, 1);
  EXPECT_FALSE(second.IsValid());
}

TEST_F(VulkanCompletionAuthorityTest, TimelineCurrentValueQueriedBeforeSubmit)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(state.queryCalls, 1);
}

TEST_F(VulkanCompletionAuthorityTest, MonotonicValues)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken first;
  VulkanCompletionToken second;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(second), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(first.timelineValue, 1U);
  EXPECT_EQ(second.timelineValue, 2U);
}

TEST_F(VulkanCompletionAuthorityTest, AcceptedMarkerEvidenceOnlyOnSuccessfulSubmission)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  VulkanGpuCompletionDependency dependency;
  ASSERT_EQ(completion->IssueMarker(token, nullptr, &dependency),
            VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_TRUE(dependency.IsValid());
  EXPECT_EQ(dependency.Token(), token);
  state.submitResult = VK_ERROR_INITIALIZATION_FAILED;
  EXPECT_EQ(completion->IssueMarker(token, nullptr, &dependency),
            VulkanCompletionIssueStatus::QUEUE_SUBMIT_FAILED);
  EXPECT_FALSE(token.IsValid());
  EXPECT_FALSE(dependency.IsValid());
}

TEST_F(VulkanCompletionAuthorityTest, ConcurrentMarkerSignalsFollowAllocationOrder)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  constexpr size_t count = 64;
  std::array<std::array<VulkanCompletionIssueStatus, count>, 2> results{};
  std::barrier start{2};
  auto issue = [&](size_t index)
  {
    start.arrive_and_wait();
    for (auto& status : results[index])
    {
      VulkanCompletionToken token;
      status = completion->IssueMarker(token);
    }
  };
  std::thread first(issue, 0);
  std::thread second(issue, 1);
  first.join();
  second.join();
  for (const auto& result : results)
    for (auto status : result)
      EXPECT_EQ(status, VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(state.submittedValues.size(), count * 2);
  for (size_t i = 0; i < state.submittedValues.size(); ++i)
    EXPECT_EQ(state.submittedValues[i], i + 1);
  EXPECT_EQ(completion->LastAllocatedValue(), count * 2);
}

TEST_F(VulkanCompletionAuthorityTest, SignalSemaphoreIsAuthoritySemaphore)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(state.signalSemaphore, completion->Semaphore());
  EXPECT_EQ(token.semaphore, completion->Semaphore());
}

TEST_F(VulkanCompletionAuthorityTest, B3QueueAuthorityUsed)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_TRUE(state.submitSawQueue);
  EXPECT_TRUE(authority->Contains(completion->QueueCoordinate()));
}

TEST_F(VulkanCompletionAuthorityTest, CombinedGraphicsPresentStillOneQueueAuthority)
{
  auto completion = Make();
  EXPECT_EQ(authority->RecordCount(), 1U);
  EXPECT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
}

TEST_F(VulkanCompletionAuthorityTest, PollPending)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.counter = 0;
  EXPECT_EQ(completion->Poll(token), VulkanCompletionPollStatus::PENDING);
}

TEST_F(VulkanCompletionAuthorityTest, PollReportsExactTimelineCounterWithoutChangingStatus)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);

  uint64_t observedCounter = UINT64_MAX;
  state.counter = token.timelineValue - 1;
  EXPECT_EQ(completion->Poll(token, observedCounter), VulkanCompletionPollStatus::PENDING);
  EXPECT_EQ(observedCounter, token.timelineValue - 1);

  state.counter = token.timelineValue;
  EXPECT_EQ(completion->Poll(token, observedCounter), VulkanCompletionPollStatus::COMPLETE);
  EXPECT_EQ(observedCounter, token.timelineValue);
}

TEST_F(VulkanCompletionAuthorityTest, PollCompleteExact)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.counter = 1;
  EXPECT_EQ(completion->Poll(token), VulkanCompletionPollStatus::COMPLETE);
}

TEST_F(VulkanCompletionAuthorityTest, PollCompleteLater)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.counter = 2;
  EXPECT_EQ(completion->Poll(token), VulkanCompletionPollStatus::COMPLETE);
}

TEST_F(VulkanCompletionAuthorityTest, WaitUsesExactSemaphoreAndTimelineValue)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.waitResult = VK_SUCCESS;

  EXPECT_EQ(completion->Wait(token, 123456789), VulkanCompletionPollStatus::COMPLETE);
  EXPECT_EQ(state.waitCalls, 1);
  EXPECT_EQ(state.waitInfo.sType, VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO);
  EXPECT_EQ(state.waitInfo.semaphoreCount, 1U);
  EXPECT_EQ(state.waitedSemaphore, completion->Semaphore());
  EXPECT_EQ(state.waitedValue, token.timelineValue);
  EXPECT_EQ(state.waitTimeout, 123456789U);
}

TEST_F(VulkanCompletionAuthorityTest, WaitTimeoutIsPendingAndDoesNotChangeToken)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  const auto originalContext = token.executionContext;
  const auto originalQueue = token.queue;
  const auto originalSemaphore = token.semaphore;
  const auto originalValue = token.timelineValue;
  state.waitResult = VK_TIMEOUT;

  EXPECT_EQ(completion->Wait(token, 42), VulkanCompletionPollStatus::PENDING);
  EXPECT_EQ(token.executionContext, originalContext);
  EXPECT_EQ(token.queue, originalQueue);
  EXPECT_EQ(token.semaphore, originalSemaphore);
  EXPECT_EQ(token.timelineValue, originalValue);
  EXPECT_EQ(completion->LastAllocatedValue(), originalValue);
  EXPECT_EQ(completion->Poll(token), VulkanCompletionPollStatus::PENDING);
}

TEST_F(VulkanCompletionAuthorityTest, ExactProgressAlreadyCompleteDoesNotWaitForNextMarker)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.counter = token.timelineValue + 2;
  VulkanCompletionProgressObservation observation;
  EXPECT_EQ(completion->WaitForExactProgress(token, 5000, &observation),
            VulkanCompletionPollStatus::COMPLETE);
  EXPECT_EQ(state.waitCalls, 0);
  EXPECT_TRUE(observation.counterObserved);
  EXPECT_FALSE(observation.waitIssued);
  EXPECT_EQ(observation.counterAtEntry, state.counter);
  EXPECT_EQ(observation.awaitedCounter, token.timelineValue);
}

TEST_F(VulkanCompletionAuthorityTest, ExactProgressWaitUsesIssuedMarkerAndPreservesErrors)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken first, second;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(second), VulkanCompletionIssueStatus::SUCCESS);
  state.waitResult = VK_TIMEOUT;
  VulkanCompletionProgressObservation observation;
  EXPECT_EQ(completion->WaitForExactProgress(second, 7000, &observation),
            VulkanCompletionPollStatus::PENDING);
  EXPECT_TRUE(observation.counterObserved);
  EXPECT_TRUE(observation.waitIssued);
  EXPECT_EQ(observation.awaitedCounter, second.timelineValue);
  EXPECT_EQ(state.waitedValue, second.timelineValue);
  EXPECT_EQ(state.waitTimeout, 7000U);
  EXPECT_EQ(completion->LastAllocatedValue(), second.timelineValue);
  state.waitResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(completion->WaitForExactProgress(second, 7000, &observation),
            VulkanCompletionPollStatus::DEVICE_LOST);
  const int waits = state.waitCalls;
  state.queryResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  EXPECT_EQ(completion->WaitForExactProgress(second, 7000, &observation),
            VulkanCompletionPollStatus::QUERY_FAILED);
  EXPECT_FALSE(observation.waitIssued);
  EXPECT_FALSE(observation.counterObserved);
  EXPECT_EQ(completion->WaitForExactProgress({}, 7000, &observation),
            VulkanCompletionPollStatus::INVALID_TOKEN);
  EXPECT_EQ(state.waitCalls, waits);
}

TEST_F(VulkanCompletionAuthorityTest, EarlierProducerMarkerOnlyQualifiesAfterDispatch)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken producer, frame, later;
  ASSERT_EQ(completion->IssueMarker(producer), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(frame), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(later), VulkanCompletionIssueStatus::SUCCESS);

  EXPECT_TRUE(CanWaitForOwnerFrameDependency(frame, frame, false, false));
  EXPECT_TRUE(CanWaitForOwnerFrameDependency(frame, frame, false, true));
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, producer, false, true));
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, producer, true, false));
  EXPECT_TRUE(CanWaitForOwnerFrameDependency(frame, producer, true, true));
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, frame, true, true));
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, later, true, true));
  EXPECT_FALSE(CanWaitForOwnerFrameDependency({}, producer, true, true));
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, {}, true, true));

  auto foreign = producer;
  foreign.executionContext = Identity(20);
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, foreign, true, true));
  foreign = producer;
  ++foreign.queue.index;
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, foreign, true, true));
  foreign = producer;
  foreign.semaphore = VK_NULL_HANDLE;
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, foreign, true, true));
  foreign = producer;
  foreign.semaphore = reinterpret_cast<VkSemaphore>(0x52);
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, foreign, true, true));
  foreign = producer;
  foreign.presentationGeneration = 1;
  EXPECT_FALSE(CanWaitForOwnerFrameDependency(frame, foreign, true, true));

  // An earlier signal cannot be mistaken for completion of the later frame.
  state.counter = producer.timelineValue;
  EXPECT_EQ(completion->Poll(producer), VulkanCompletionPollStatus::COMPLETE);
  EXPECT_EQ(completion->Poll(frame), VulkanCompletionPollStatus::PENDING);
}

TEST_F(VulkanCompletionAuthorityTest, ExactProgressWakeIsSingleUseUntilMarkerChanges)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken first, second;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  ASSERT_EQ(completion->IssueMarker(second), VulkanCompletionIssueStatus::SUCCESS);
  VulkanExactCompletionWakeState wake;
  EXPECT_TRUE(wake.ShouldWaitForExact(first));
  EXPECT_TRUE(wake.ShouldWaitForExact(first)); // A timeout does not consume the wake.
  EXPECT_FALSE(wake.WasCompleted(first));
  wake.MarkCompleted(first);
  EXPECT_TRUE(wake.WasCompleted(first));
  EXPECT_FALSE(wake.WasCompleted(second));
  EXPECT_FALSE(wake.ShouldWaitForExact(first));
  EXPECT_FALSE(wake.ShouldWaitForExact(first));
  EXPECT_TRUE(wake.ShouldWaitForExact(second));
  EXPECT_FALSE(wake.WasCompleted(first));
  wake.MarkCompleted(second);
  EXPECT_FALSE(wake.ShouldWaitForExact(second));
  EXPECT_FALSE(wake.ShouldWaitForExact(std::nullopt));
  EXPECT_TRUE(wake.ShouldWaitForExact(second));
}

TEST_F(VulkanCompletionAuthorityTest, WaitForProgressWaitsForTheValueAfterTheCurrentCounter)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  state.counter = 41;
  state.waitResult = VK_SUCCESS;

  EXPECT_EQ(completion->WaitForProgress(2000000), VulkanCompletionPollStatus::COMPLETE);
  EXPECT_EQ(state.queryCalls, 1);
  EXPECT_EQ(state.waitCalls, 1);
  EXPECT_EQ(state.waitInfo.semaphoreCount, 1U);
  EXPECT_EQ(state.waitedSemaphore, completion->Semaphore());
  EXPECT_EQ(state.waitedValue, 42U);
  EXPECT_EQ(state.waitTimeout, 2000000U);
  // A progress wait allocates nothing.
  EXPECT_EQ(completion->LastAllocatedValue(), 0U);
}

TEST_F(VulkanCompletionAuthorityTest, WaitForProgressClassifiesTimeoutAndFailures)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);

  state.waitResult = VK_TIMEOUT;
  EXPECT_EQ(completion->WaitForProgress(1), VulkanCompletionPollStatus::PENDING);
  state.waitResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(completion->WaitForProgress(1), VulkanCompletionPollStatus::DEVICE_LOST);
  state.waitResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  EXPECT_EQ(completion->WaitForProgress(1), VulkanCompletionPollStatus::WAIT_FAILED);

  const int waitsBeforeQueryFailure = state.waitCalls;
  state.queryResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(completion->WaitForProgress(1), VulkanCompletionPollStatus::DEVICE_LOST);
  state.queryResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  EXPECT_EQ(completion->WaitForProgress(1), VulkanCompletionPollStatus::QUERY_FAILED);
  EXPECT_EQ(state.waitCalls, waitsBeforeQueryFailure);
}

TEST_F(VulkanCompletionAuthorityTest, WaitForProgressWithoutSemaphoreFails)
{
  auto completion = Make();
  EXPECT_EQ(completion->WaitForProgress(1), VulkanCompletionPollStatus::WAIT_FAILED);
  EXPECT_EQ(state.waitCalls, 0);
}

TEST_F(VulkanCompletionAuthorityTest, WaitDeviceLostIsClassified)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.waitResult = VK_ERROR_DEVICE_LOST;
  EXPECT_EQ(completion->Wait(token, 1), VulkanCompletionPollStatus::DEVICE_LOST);
}

TEST_F(VulkanCompletionAuthorityTest, WaitRejectsInvalidTokenAndWrongExecutionDomain)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  EXPECT_EQ(completion->Wait({}, 1), VulkanCompletionPollStatus::INVALID_TOKEN);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  auto wrongSemaphore = token;
  wrongSemaphore.semaphore = reinterpret_cast<VkSemaphore>(0x52);
  EXPECT_EQ(completion->Wait(wrongSemaphore, 1), VulkanCompletionPollStatus::INVALID_TOKEN);
  auto wrongQueue = token;
  wrongQueue.queue = {4, 0};
  EXPECT_EQ(completion->Wait(wrongQueue, 1), VulkanCompletionPollStatus::INVALID_TOKEN);
  token.executionContext = Identity(20);
  EXPECT_EQ(completion->Wait(token, 1), VulkanCompletionPollStatus::WRONG_EXECUTION_DOMAIN);
  EXPECT_EQ(state.waitCalls, 0);
}

TEST_F(VulkanCompletionAuthorityTest, WaitOtherErrorIsNotReportedAsTimeout)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.waitResult = VK_ERROR_INITIALIZATION_FAILED;
  EXPECT_EQ(completion->Wait(token, 1), VulkanCompletionPollStatus::WAIT_FAILED);
}

TEST_F(VulkanCompletionAuthorityTest, WrongGenerationRejected)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  token.executionContext = Identity(20);
  EXPECT_EQ(completion->Poll(token), VulkanCompletionPollStatus::WRONG_EXECUTION_DOMAIN);
}

TEST_F(VulkanCompletionAuthorityTest, WrongQueueTokenRejected)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  token.queue = {4, 0};
  EXPECT_EQ(completion->Poll(token), VulkanCompletionPollStatus::INVALID_TOKEN);
}

TEST_F(VulkanCompletionAuthorityTest, SubmitFailureReturnsNoToken)
{
  state.submitResult = VK_ERROR_INITIALIZATION_FAILED;
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  EXPECT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::QUEUE_SUBMIT_FAILED);
  EXPECT_FALSE(token.IsValid());
}

TEST_F(VulkanCompletionAuthorityTest, FailedValueNotReused)
{
  state.submitResult = VK_ERROR_INITIALIZATION_FAILED;
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken failed;
  EXPECT_EQ(completion->IssueMarker(failed), VulkanCompletionIssueStatus::QUEUE_SUBMIT_FAILED);
  state.submitResult = VK_SUCCESS;
  VulkanCompletionToken next;
  ASSERT_EQ(completion->IssueMarker(next), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(next.timelineValue, 2U);
}

TEST_F(VulkanCompletionAuthorityTest, QueryFailureNotComplete)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.queryResult = VK_ERROR_INITIALIZATION_FAILED;
  EXPECT_EQ(completion->Poll(token), VulkanCompletionPollStatus::QUERY_FAILED);
  EXPECT_NE(completion->Poll(token), VulkanCompletionPollStatus::COMPLETE);
}

TEST_F(VulkanCompletionAuthorityTest, DeviceLostClassified)
{
  state.submitResult = VK_ERROR_DEVICE_LOST;
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  EXPECT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::DEVICE_LOST);
}

TEST_F(VulkanCompletionAuthorityTest, MovePreservesTimelineState)
{
  auto completion = Make(19, 37);
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken first;
  ASSERT_EQ(completion->IssueMarker(first), VulkanCompletionIssueStatus::SUCCESS);
  VulkanCompletionAuthority moved(std::move(*completion));
  VulkanCompletionToken second;
  ASSERT_EQ(moved.IssueMarker(second), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(moved.ExecutionContext(), Identity());
  EXPECT_EQ(second.timelineValue, 2U);
  EXPECT_EQ(moved.Semaphore(), first.semaphore);
  EXPECT_EQ(moved.MaxTimelineSemaphoreValueDifference(), 37U);
}

TEST_F(VulkanCompletionAuthorityTest, DestroySemaphoreExactlyOnce)
{
  {
    auto completion = Make();
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  }
  EXPECT_EQ(state.destroyCalls, 1);
}

TEST_F(VulkanCompletionAuthorityTest, NoWaitOrIdleApi)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  state.counter = token.timelineValue;
  EXPECT_EQ(completion->Poll(token), VulkanCompletionPollStatus::COMPLETE);
  EXPECT_EQ(state.queryCalls, 2);
  EXPECT_EQ(state.waitCalls, 0);
}

TEST_F(VulkanCompletionAuthorityTest, NoCommandBufferCreation)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(state.submitInfo.commandBufferCount, 0U);
}

TEST_F(VulkanCompletionAuthorityTest, NoLibplaceboDependency)
{
  SUCCEED();
}

TEST_F(VulkanCompletionAuthorityTest, NoSurfaceSwapchainPresentation)
{
  auto completion = Make();
  EXPECT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  EXPECT_EQ(state.submitCalls, 0);
}

namespace
{
// Event-injected fake: no sleeps, no periodic polling. The test timeout is a
// watchdog only; it never confers completion or ownership.
struct ObserverTransport
{
  const VkSemaphore control = reinterpret_cast<VkSemaphore>(0x61);
  std::mutex mutex;
  std::condition_variable changed;
  uint64_t execution{};
  uint64_t controlValue{};
  unsigned waits{};
  unsigned destroys{};
  bool lost{};
  bool failSignal{};
  bool failQuery{};
  bool validWait{true};
  std::vector<VulkanCompletionToken> notifications;

  bool AwaitWaits(unsigned count)
  {
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, std::chrono::seconds(5), [&] { return waits >= count; });
  }
  bool AwaitNotifications(unsigned count)
  {
    std::unique_lock lock(mutex);
    return changed.wait_for(lock, std::chrono::seconds(5), [&] { return notifications.size() >= count; });
  }
  void Complete(uint64_t value)
  {
    std::lock_guard lock(mutex);
    execution = value;
    changed.notify_all();
  }
  void LoseDevice()
  {
    std::lock_guard lock(mutex);
    lost = true;
    changed.notify_all();
  }
};
ObserverTransport* g_observerTransport{};

VKAPI_ATTR VkResult VKAPI_CALL ObserverCreate(VkDevice, const VkSemaphoreCreateInfo*,
                                             const VkAllocationCallbacks*, VkSemaphore* semaphore)
{
  *semaphore = g_observerTransport->control;
  return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL ObserverDestroy(VkDevice, VkSemaphore, const VkAllocationCallbacks*)
{
  auto& state = *g_observerTransport;
  std::lock_guard lock(state.mutex);
  ++state.destroys;
}
VKAPI_ATTR VkResult VKAPI_CALL ObserverWait(VkDevice, const VkSemaphoreWaitInfo* info, uint64_t timeout)
{
  auto& state = *g_observerTransport;
  std::unique_lock lock(state.mutex);
  ++state.waits;
  state.validWait &= info->flags == VK_SEMAPHORE_WAIT_ANY_BIT && info->semaphoreCount == 2 &&
                     info->pSemaphores[0] == Semaphore && info->pSemaphores[1] == state.control &&
                     timeout == UINT64_MAX;
  state.changed.notify_all();
  state.changed.wait(lock, [&] {
    return state.lost || state.execution >= info->pValues[0] ||
           state.controlValue >= info->pValues[1];
  });
  return state.lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL ObserverCounter(VkDevice, VkSemaphore semaphore, uint64_t* value)
{
  auto& state = *g_observerTransport;
  std::lock_guard lock(state.mutex);
  if (state.lost)
    return VK_ERROR_DEVICE_LOST;
  if (state.failQuery)
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  if (semaphore != Semaphore)
    return VK_ERROR_UNKNOWN;
  *value = state.execution;
  return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL ObserverSignal(VkDevice, const VkSemaphoreSignalInfo* info)
{
  auto& state = *g_observerTransport;
  std::lock_guard lock(state.mutex);
  if (state.failSignal)
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  if (info->semaphore != state.control || info->value <= state.controlValue)
    return VK_ERROR_UNKNOWN;
  state.controlValue = info->value;
  state.changed.notify_all();
  return VK_SUCCESS;
}

class VulkanCompletionObserverTest : public testing::Test
{
protected:
  ObserverTransport transport;
  std::unique_ptr<VulkanCompletionObserver> observer;

  void SetUp() override
  {
    g_observerTransport = &transport;
    observer = std::make_unique<VulkanCompletionObserver>(Device, VulkanCompletionObserver::Api{
        ObserverCreate, ObserverDestroy, ObserverWait, ObserverCounter, ObserverSignal});
    ASSERT_TRUE(observer->Start());
  }
  void TearDown() override
  {
    // Ensure even a failed assertion cannot leave a fake native wait stranded.
    {
      std::lock_guard lock(transport.mutex);
      transport.failSignal = false;
    }
    EXPECT_TRUE(observer->Stop());
    EXPECT_EQ(transport.destroys, 1U);
    EXPECT_TRUE(transport.validWait);
    observer.reset();
    g_observerTransport = nullptr;
  }
  static VulkanCompletionToken Token(uint64_t value, uint64_t generation = 1)
  {
    return {Identity(), {3, 0}, Semaphore, value, generation};
  }
  bool Register(const VulkanCompletionToken& token)
  {
    return observer->Register(token, [this](const auto& completed) {
      std::lock_guard lock(transport.mutex);
      transport.notifications.push_back(completed);
      transport.changed.notify_all();
    });
  }
};
} // namespace

TEST_F(VulkanCompletionObserverTest, ExactCompletionNotifiesOnce)
{
  const auto token = Token(2);
  ASSERT_TRUE(Register(token));
  ASSERT_TRUE(transport.AwaitWaits(1));
  ASSERT_TRUE(Register(token));
  transport.Complete(2);
  ASSERT_TRUE(transport.AwaitNotifications(1));
  EXPECT_EQ(observer->Result(token), VulkanCompletionPollStatus::COMPLETE);
  ASSERT_TRUE(Register(token));
  ASSERT_TRUE(observer->Stop());
  EXPECT_EQ(transport.waits, 1U);
  EXPECT_EQ(transport.notifications, std::vector<VulkanCompletionToken>{token});
}

TEST_F(VulkanCompletionObserverTest, CompletionBeforeRegistrationIsDelivered)
{
  const auto token = Token(2);
  transport.Complete(2);
  ASSERT_TRUE(Register(token));
  ASSERT_TRUE(transport.AwaitNotifications(1));
  EXPECT_EQ(observer->Result(token), VulkanCompletionPollStatus::COMPLETE);
}

TEST_F(VulkanCompletionObserverTest, ReplacementInterruptsOldWaitWithoutCompletingIt)
{
  const auto old = Token(9), replacement = Token(3, 2);
  ASSERT_TRUE(Register(old));
  ASSERT_TRUE(transport.AwaitWaits(1));
  ASSERT_TRUE(Register(replacement));
  ASSERT_TRUE(transport.AwaitWaits(2));
  EXPECT_FALSE(observer->Result(old));
  transport.Complete(3);
  ASSERT_TRUE(transport.AwaitNotifications(1));
  EXPECT_EQ(observer->Result(replacement), VulkanCompletionPollStatus::COMPLETE);
  ASSERT_TRUE(observer->Stop());
  EXPECT_EQ(transport.notifications, std::vector<VulkanCompletionToken>{replacement});
}

TEST_F(VulkanCompletionObserverTest, CancelAndStopDoNotFabricateCompletion)
{
  const auto token = Token(9);
  ASSERT_TRUE(Register(token));
  ASSERT_TRUE(transport.AwaitWaits(1));
  ASSERT_TRUE(observer->Cancel());
  EXPECT_FALSE(observer->Result(token));
  ASSERT_TRUE(observer->Stop());
  EXPECT_TRUE(transport.notifications.empty());
  EXPECT_EQ(transport.execution, 0U);
}

TEST_F(VulkanCompletionObserverTest, DeviceLossIsNotCompletion)
{
  const auto token = Token(9);
  ASSERT_TRUE(Register(token));
  ASSERT_TRUE(transport.AwaitWaits(1));
  transport.LoseDevice();
  ASSERT_TRUE(transport.AwaitNotifications(1));
  EXPECT_EQ(observer->Result(token), VulkanCompletionPollStatus::DEVICE_LOST);
}

TEST_F(VulkanCompletionObserverTest, CounterFailureIsNotCompletion)
{
  const auto token = Token(9);
  transport.failQuery = true;
  ASSERT_TRUE(Register(token));
  ASSERT_TRUE(transport.AwaitWaits(1));
  transport.Complete(9);
  ASSERT_TRUE(transport.AwaitNotifications(1));
  EXPECT_EQ(observer->Result(token), VulkanCompletionPollStatus::QUERY_FAILED);
}

TEST_F(VulkanCompletionObserverTest, FailedControlSignalRetainsNativeWaitReferences)
{
  ASSERT_TRUE(Register(Token(9)));
  ASSERT_TRUE(transport.AwaitWaits(1));
  {
    std::lock_guard lock(transport.mutex);
    transport.failSignal = true;
  }
  EXPECT_FALSE(observer->Stop());
  EXPECT_EQ(transport.destroys, 0U);
  EXPECT_FALSE(Register(Token(10)));
  {
    std::lock_guard lock(transport.mutex);
    transport.failSignal = false;
  }
  ASSERT_TRUE(observer->Stop());
  EXPECT_TRUE(transport.notifications.empty());
}

TEST_F(VulkanCompletionObserverTest, CompletionWakesIndependentPresentationReleaseWait)
{
  auto signal = std::make_shared<CApplicationWakeSignal>();
  const auto observed = signal->Snapshot();
  const auto token = Token(2);
  const auto notify = [signal](const auto& completed)
  {
    signal->Notify(ApplicationWakeReason::GPU_COMPLETION, completed.timelineValue);
  };
  ASSERT_TRUE(observer->Register(token, notify));
  ASSERT_TRUE(transport.AwaitWaits(1));
  signal->Notify(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
  EXPECT_EQ(signal->SnapshotGuiWork(), observed);
  transport.Complete(2);
  const auto wake = signal->WaitForPresentationReleaseUntil(
      observed, std::chrono::steady_clock::now() + std::chrono::seconds(2));
  ASSERT_TRUE(wake.notified);
  EXPECT_EQ(observer->Result(token), VulkanCompletionPollStatus::COMPLETE);
  EXPECT_EQ(signal->SnapshotGuiWork(), observed);
  EXPECT_EQ(wake.generationAtReturn, observed + 2);
  // A changed presentation wait category must not reissue the same completed wake.
  ASSERT_TRUE(observer->Register(token, notify));
  ASSERT_TRUE(observer->Stop());
  EXPECT_EQ(signal->Snapshot(), wake.generationAtReturn);
  EXPECT_EQ(transport.waits, 1U);
}
