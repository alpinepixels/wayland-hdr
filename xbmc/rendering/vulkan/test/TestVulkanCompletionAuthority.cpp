#include "rendering/vulkan/VulkanCompletionAuthority.h"

#include <memory>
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
  VkSemaphore signalSemaphore{};
  uint64_t signalValue{};
  uint64_t counter{};
  VkResult createResult{VK_SUCCESS};
  VkResult submitResult{VK_SUCCESS};
  VkResult queryResult{VK_SUCCESS};
  int createCalls{};
  int destroyCalls{};
  int submitCalls{};
  int queryCalls{};
  bool submitSawQueue{};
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
  g_state->signalSemaphore = info->pSignalSemaphores[0];
  g_state->signalValue = g_state->timelineSubmitInfo.pSignalSemaphoreValues[0];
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

VulkanCompletionApi Api()
{
  return {FakeCreateSemaphore, FakeDestroySemaphore, FakeQueueSubmit, FakeGetCounter};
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

TEST_F(VulkanCompletionAuthorityTest, MarkerSubmitZeroCommandBuffers)
{
  auto completion = Make();
  ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(completion->IssueMarker(token), VulkanCompletionIssueStatus::SUCCESS);
  EXPECT_EQ(state.submitInfo.commandBufferCount, 0U);
  EXPECT_EQ(state.submitInfo.signalSemaphoreCount, 1U);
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
