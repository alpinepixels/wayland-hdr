#include "rendering/vulkan/VulkanCommandPool.h"

#include <memory>
#include <limits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace
{
const VkDevice Device = reinterpret_cast<VkDevice>(0x31);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x41);
const VkCommandPool Pool = reinterpret_cast<VkCommandPool>(0x51);
const VkCommandBuffer Buffer0 = reinterpret_cast<VkCommandBuffer>(0x61);
const VkCommandBuffer Buffer1 = reinterpret_cast<VkCommandBuffer>(0x62);
const VkCommandBuffer Buffer2 = reinterpret_cast<VkCommandBuffer>(0x63);
const VkCommandBuffer Buffer3 = reinterpret_cast<VkCommandBuffer>(0x64);
const VkSemaphore Semaphore = reinterpret_cast<VkSemaphore>(0x71);
const VkSemaphore AcquireSemaphore = reinterpret_cast<VkSemaphore>(0x72);
const VkSemaphore RenderFinishedSemaphore = reinterpret_cast<VkSemaphore>(0x73);

GraphicsExecutionContextIdentity Identity(uint64_t generation = 19)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

struct CommandState
{
  VkCommandPoolCreateInfo poolInfo{};
  VkCommandBufferAllocateInfo allocateInfo{};
  VkCommandBuffer submitted{};
  uint32_t waitCount{};
  uint32_t signalCount{};
  uint32_t waitValueCount{};
  uint32_t signalValueCount{};
  std::vector<VkPipelineStageFlags> waitStages;
  std::vector<uint64_t> waitValues;
  std::vector<uint64_t> signalValues;
  std::vector<VkSemaphore> signalSemaphores;
  VkResult createResult{VK_SUCCESS};
  VkResult allocateResult{VK_SUCCESS};
  VkResult resetResult{VK_SUCCESS};
  VkResult beginResult{VK_SUCCESS};
  VkResult endResult{VK_SUCCESS};
  VkResult submitResult{VK_SUCCESS};
  int createCalls{};
  int destroyCalls{};
  int allocateCalls{};
  int resetCalls{};
  int beginCalls{};
  int endCalls{};
  int submitCalls{};
  int queryCreates{}, queryDestroys{}, queryResets{}, timestampWrites{}, queryReads{};
  VkResult queryCreateResult{VK_SUCCESS}, queryReadResult{VK_SUCCESS};
  uint64_t queryStartAvailable{1}, queryEndAvailable{1};
  VkQueryResultFlags queryReadFlags{};
  std::vector<uint32_t> queryIndices;
  std::vector<VkPipelineStageFlagBits> timestampStages;
};

struct CompletionState
{
  uint64_t counter{};
  VkSemaphore waitedSemaphore{};
  uint64_t waitedValue{};
  uint64_t waitTimeout{};
  VkResult queryResult{VK_SUCCESS};
  VkResult waitResult{VK_SUCCESS};
  int createCalls{};
  int destroyCalls{};
  int submitCalls{};
  int queryCalls{};
  int waitCalls{};
};

CommandState* g_command{};
CompletionState* g_completion{};

VKAPI_ATTR VkResult VKAPI_CALL CreatePool(VkDevice, const VkCommandPoolCreateInfo* info,
                                           const VkAllocationCallbacks*, VkCommandPool* pool)
{
  ++g_command->createCalls; g_command->poolInfo = *info; *pool = Pool; return g_command->createResult;
}
VKAPI_ATTR void VKAPI_CALL DestroyPool(VkDevice, VkCommandPool, const VkAllocationCallbacks*)
{
  ++g_command->destroyCalls;
}
VKAPI_ATTR VkResult VKAPI_CALL Allocate(VkDevice, const VkCommandBufferAllocateInfo* info,
                                         VkCommandBuffer* buffers)
{
  ++g_command->allocateCalls; g_command->allocateInfo = *info;
  buffers[0] = Buffer0;
  if (info->commandBufferCount > 1) buffers[1] = Buffer1;
  if (info->commandBufferCount > 2) buffers[2] = Buffer2;
  if (info->commandBufferCount > 3) buffers[3] = Buffer3;
  return g_command->allocateResult;
}
VKAPI_ATTR VkResult VKAPI_CALL ResetBuffer(VkCommandBuffer, VkCommandBufferResetFlags)
{
  ++g_command->resetCalls; return g_command->resetResult;
}
VKAPI_ATTR VkResult VKAPI_CALL BeginBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*)
{
  ++g_command->beginCalls; return g_command->beginResult;
}
VKAPI_ATTR VkResult VKAPI_CALL EndBuffer(VkCommandBuffer)
{
  ++g_command->endCalls; return g_command->endResult;
}
VKAPI_ATTR VkResult VKAPI_CALL SubmitCommand(VkQueue, uint32_t, const VkSubmitInfo* info, VkFence)
{
  ++g_command->submitCalls;
  g_command->submitted = *info->pCommandBuffers;
  g_command->waitCount = info->waitSemaphoreCount;
  g_command->waitStages.clear();
  if (info->waitSemaphoreCount != 0)
    g_command->waitStages.assign(info->pWaitDstStageMask,
                                 info->pWaitDstStageMask + info->waitSemaphoreCount);
  g_command->signalCount = info->signalSemaphoreCount;
  g_command->signalSemaphores.assign(info->pSignalSemaphores,
                                     info->pSignalSemaphores + info->signalSemaphoreCount);
  const auto* timeline = static_cast<const VkTimelineSemaphoreSubmitInfo*>(info->pNext);
  if (timeline)
  {
    g_command->waitValueCount = timeline->waitSemaphoreValueCount;
    g_command->signalValueCount = timeline->signalSemaphoreValueCount;
    g_command->waitValues.assign(timeline->pWaitSemaphoreValues,
                                 timeline->pWaitSemaphoreValues + timeline->waitSemaphoreValueCount);
    g_command->signalValues.assign(timeline->pSignalSemaphoreValues,
                                   timeline->pSignalSemaphoreValues + timeline->signalSemaphoreValueCount);
  }
  return g_command->submitResult;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                                const VkAllocationCallbacks*, VkSemaphore* semaphore)
{
  ++g_completion->createCalls; *semaphore = Semaphore; return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore, const VkAllocationCallbacks*)
{
  ++g_completion->destroyCalls;
}
VKAPI_ATTR VkResult VKAPI_CALL SubmitMarker(VkQueue, uint32_t, const VkSubmitInfo*, VkFence)
{
  ++g_completion->submitCalls; return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL Counter(VkDevice, VkSemaphore, uint64_t* value)
{
  ++g_completion->queryCalls; *value = g_completion->counter; return g_completion->queryResult;
}
VKAPI_ATTR VkResult VKAPI_CALL WaitSemaphores(VkDevice, const VkSemaphoreWaitInfo* info,
                                               uint64_t timeout)
{
  ++g_completion->waitCalls;
  g_completion->waitedSemaphore = info->semaphoreCount == 1 ? info->pSemaphores[0] : VK_NULL_HANDLE;
  g_completion->waitedValue = info->semaphoreCount == 1 ? info->pValues[0] : 0;
  g_completion->waitTimeout = timeout;
  return g_completion->waitResult;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateQuery(VkDevice device, const VkQueryPoolCreateInfo* info,
    const VkAllocationCallbacks*, VkQueryPool* pool)
{
  EXPECT_EQ(device, Device);
  EXPECT_EQ(info->queryType, VK_QUERY_TYPE_TIMESTAMP);
  ++g_command->queryCreates;
  if (g_command->queryCreateResult == VK_SUCCESS)
    *pool = reinterpret_cast<VkQueryPool>(0x81);
  return g_command->queryCreateResult;
}
VKAPI_ATTR void VKAPI_CALL DestroyQuery(VkDevice device, VkQueryPool, const VkAllocationCallbacks*)
{
  EXPECT_EQ(device, Device);
  ++g_command->queryDestroys;
}
VKAPI_ATTR void VKAPI_CALL ResetQuery(VkCommandBuffer, VkQueryPool, uint32_t first, uint32_t count)
{
  EXPECT_EQ(count, 2U);
  g_command->queryIndices.push_back(first);
  ++g_command->queryResets;
}
VKAPI_ATTR void VKAPI_CALL WriteTimestamp(VkCommandBuffer, VkPipelineStageFlagBits stage,
    VkQueryPool, uint32_t)
{
  g_command->timestampStages.push_back(stage);
  ++g_command->timestampWrites;
}
VKAPI_ATTR VkResult VKAPI_CALL ReadQueries(VkDevice device, VkQueryPool, uint32_t, uint32_t count,
    size_t size, void* data, VkDeviceSize stride, VkQueryResultFlags flags)
{
  EXPECT_EQ(device, Device);
  EXPECT_EQ(count, 2U);
  EXPECT_EQ(size, 4 * sizeof(uint64_t));
  EXPECT_EQ(stride, 2 * sizeof(uint64_t));
  EXPECT_EQ(flags & VK_QUERY_RESULT_WAIT_BIT, 0U);
  EXPECT_NE(flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, 0U);
  g_command->queryReadFlags = flags;
  ++g_command->queryReads;
  auto* ticks = static_cast<uint64_t*>(data);
  ticks[0] = 100; ticks[1] = g_command->queryStartAvailable;
  ticks[2] = 200; ticks[3] = g_command->queryEndAvailable;
  return g_command->queryReadResult;
}

VulkanCommandNativeApi CommandApi()
{
  return {CreatePool, DestroyPool, Allocate, ResetBuffer, BeginBuffer, EndBuffer, SubmitCommand,
          CreateQuery, DestroyQuery, ResetQuery, WriteTimestamp, ReadQueries};
}
VulkanCompletionApi CompletionApi()
{
  return {CreateSemaphore, DestroySemaphore, SubmitMarker, Counter, WaitSemaphores};
}
} // namespace

class VulkanCommandPoolTest : public testing::Test
{
protected:
  CommandState command;
  CompletionState completionState;
  std::unique_ptr<VulkanQueueAuthority> queues;
  std::unique_ptr<VulkanCompletionAuthority> completion;

  void SetUp() override
  {
    g_command = &command; g_completion = &completionState;
    queues = std::make_unique<VulkanQueueAuthority>(
        Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{{3, 0}, Queue}}});
    completion = std::make_unique<VulkanCompletionAuthority>(
        Device, *queues, Identity(), VulkanQueueCoordinate{3, 0}, UINT64_MAX, CompletionApi());
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  }
  void TearDown() override
  {
    completion.reset();
    queues.reset();
    g_command = nullptr;
    g_completion = nullptr;
  }

  void TimestampQueue(uint32_t bits = 48, float period = 2.5F)
  {
    completion.reset();
    queues = std::make_unique<VulkanQueueAuthority>(
        Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{3, 0}, Queue, bits}}, period);
    completion = std::make_unique<VulkanCompletionAuthority>(
        Device, *queues, Identity(), VulkanQueueCoordinate{3, 0}, UINT64_MAX, CompletionApi());
    ASSERT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  }

  std::unique_ptr<VulkanCommandPool> Make(std::size_t capacity = 2,
                                           GraphicsExecutionContextIdentity identity = Identity(),
                                           VulkanQueueCoordinate queue = {3, 0})
  {
    return std::make_unique<VulkanCommandPool>(Device, *queues, identity, queue, capacity,
                                               CommandApi());
  }
};

TEST_F(VulkanCommandPoolTest, InitializesExactPoolFamilyAndCapacity)
{
  auto pool = Make();
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  EXPECT_EQ(pool->NativePool(), Pool);
  EXPECT_EQ(pool->Capacity(), 2U);
  EXPECT_EQ(command.poolInfo.queueFamilyIndex, 3U);
  EXPECT_TRUE(command.poolInfo.flags & VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT);
  EXPECT_EQ(command.allocateInfo.commandBufferCount, 2U);
}

TEST_F(VulkanCommandPoolTest, BeginEndStateMachineAndNoQueueOperation)
{
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  EXPECT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::RECORDING);
  EXPECT_EQ(command.submitCalls, 0);
  EXPECT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::EXECUTABLE);
}

TEST_F(VulkanCommandPoolTest, RuntimeOriginIsImmutableAndUnknownCommandsRemainVisible)
{
  auto pool = Make(4);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  const VulkanCommandOrigin predecessor{11, 4, Identity(), true};
  const VulkanCommandOrigin candidate{12, 1, Identity(), true};
  VulkanCommandRecording predecessorCommand;
  VulkanCommandRecording candidateCommand;
  VulkanCommandRecording unknownCommand;
  VulkanCommandRecording unqualifiedForeignCommand;
  ASSERT_EQ(pool->Begin(predecessorCommand, Identity(), predecessor),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(candidateCommand, Identity(), candidate),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(unknownCommand, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(unqualifiedForeignCommand, Identity(),
                        VulkanCommandOrigin{13, 9, Identity(), false}),
            VulkanCommandBeginStatus::SUCCESS);

  EXPECT_EQ(predecessorCommand.origin, predecessor);
  EXPECT_EQ(candidateCommand.origin, candidate);
  EXPECT_FALSE(unknownCommand.origin.IsValid());
  const auto candidateObservation = pool->ObserveRuntime(candidate);
  EXPECT_EQ(candidateObservation.runtimeOutstanding, 1U);
  EXPECT_EQ(candidateObservation.otherRuntimeOutstanding, 1U);
  EXPECT_EQ(candidateObservation.unknownOutstanding, 2U);
  EXPECT_FALSE(candidateObservation.IsLocallyComplete());

  auto tamperedCandidate = candidateCommand;
  ++tamperedCandidate.origin.runtimeGeneration;
  EXPECT_EQ(pool->End(tamperedCandidate, Identity()), VulkanCommandEndStatus::INVALID_RECORDING);

  ASSERT_EQ(pool->Abort(unknownCommand, Identity()), VulkanCommandAbortStatus::SUCCESS);
  ASSERT_EQ(pool->Abort(unqualifiedForeignCommand, Identity()),
            VulkanCommandAbortStatus::SUCCESS);
  ASSERT_EQ(pool->Abort(candidateCommand, Identity()), VulkanCommandAbortStatus::SUCCESS);
  const auto afterExactCandidateAbort = pool->ObserveRuntime(candidate);
  EXPECT_EQ(afterExactCandidateAbort.runtimeOutstanding, 0U);
  EXPECT_EQ(afterExactCandidateAbort.unknownOutstanding, 0U);
  EXPECT_EQ(afterExactCandidateAbort.otherRuntimeOutstanding, 1U);
  EXPECT_TRUE(afterExactCandidateAbort.IsLocallyComplete());
  EXPECT_EQ(pool->Abort(predecessorCommand, Identity()), VulkanCommandAbortStatus::SUCCESS);
}

TEST_F(VulkanCommandPoolTest, RuntimeOriginMustMatchExecutionContext)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  const VulkanCommandOrigin wrongContext{11, 4, Identity(20), true};
  EXPECT_EQ(pool->Begin(recording, Identity(), wrongContext),
            VulkanCommandBeginStatus::INVALID_EXECUTION_DOMAIN);
  EXPECT_FALSE(recording.IsValid());
}

TEST_F(VulkanCommandPoolTest, CapacityExhaustionHasNoNativeSideEffect)
{
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording first, second;
  ASSERT_EQ(pool->Begin(first, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_EQ(pool->Begin(second, Identity()), VulkanCommandBeginStatus::CAPACITY_EXHAUSTED);
  EXPECT_EQ(command.beginCalls, 1);
}

TEST_F(VulkanCommandPoolTest, StaleIdentityRejectedBeforeRecording)
{
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  EXPECT_EQ(pool->Begin(recording, Identity(20)), VulkanCommandBeginStatus::INVALID_EXECUTION_DOMAIN);
  EXPECT_EQ(command.resetCalls, 0);
}

TEST_F(VulkanCommandPoolTest, UnknownQueueRejectedBeforePoolCreation)
{
  auto pool = Make(1, Identity(), {9, 0});
  EXPECT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::GRAPHICS_QUEUE_NOT_REGISTERED);
  EXPECT_EQ(command.createCalls, 0);
}

TEST_F(VulkanCommandPoolTest, BeginFailureIsAtomic)
{
  command.beginResult = VK_ERROR_INITIALIZATION_FAILED;
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  EXPECT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::BEGIN_FAILED);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::FREE);
}

TEST_F(VulkanCommandPoolTest, EndFailureDoesNotPublishExecutable)
{
  command.endResult = VK_ERROR_INITIALIZATION_FAILED;
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording; ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::END_FAILED);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::RECORDING);
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::INVALID_COMMAND);
}

TEST_F(VulkanCommandPoolTest, SubmitUsesAuthorityAndRetainsToken)
{
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording; ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_EQ(command.submitted, Buffer0);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::SUBMITTED_PENDING);
  // The completion marker is signalled by the command's own submission: no
  // second queue submission can fall between the command and its token.
  EXPECT_EQ(command.submitCalls, 1);
  EXPECT_EQ(completionState.submitCalls, 0);
  EXPECT_EQ(command.waitCount, 0);
  ASSERT_EQ(command.signalSemaphores.size(), 1U);
  EXPECT_EQ(command.signalSemaphores[0], Semaphore);
}

TEST_F(VulkanCommandPoolTest, ForeignQueueAuthorityCannotAllocateSharedMarker)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanQueueAuthority otherQueues(
      Identity(), std::vector<VulkanQueueAuthority::QueueBinding>{{{3, 0}, Queue}});
  VulkanCompletionAuthority foreign(Device, otherQueues, Identity(), {3, 0}, UINT64_MAX,
                                    CompletionApi());
  ASSERT_EQ(foreign.Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  EXPECT_EQ(pool->Submit(recording, Identity(), foreign, token),
            VulkanCommandSubmitStatus::INVALID_EXECUTION_DOMAIN);
  const VulkanCommandSubmitSynchronization synchronization{};
  EXPECT_EQ(pool->Submit(recording, Identity(), foreign, synchronization, token),
            VulkanCommandSubmitStatus::INVALID_EXECUTION_DOMAIN);
  EXPECT_FALSE(token.IsValid());
  EXPECT_EQ(foreign.LastAllocatedValue(), 0U);
  EXPECT_EQ(completionState.submitCalls, 0);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::EXECUTABLE);
}

TEST_F(VulkanCommandPoolTest, OneSubmitCarriesBinaryWaitAndRenderFinishedSignal)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  const VulkanBinarySemaphoreWait wait{AcquireSemaphore,
                                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT};
  const VulkanBinarySemaphoreSignal signal{RenderFinishedSemaphore};
  const VulkanCommandSubmitSynchronization synchronization{&wait, 1, &signal, 1};
  VulkanCompletionToken token;
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion, synchronization, token),
            VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_TRUE(token.IsValid());
  EXPECT_EQ(command.waitCount, 1U);
  EXPECT_EQ(command.signalCount, 2U);
  ASSERT_EQ(command.signalSemaphores.size(), 2U);
  EXPECT_EQ(command.signalSemaphores[0], RenderFinishedSemaphore);
  EXPECT_EQ(command.signalSemaphores[1], Semaphore);
  EXPECT_EQ(command.waitValueCount, 1U);
  ASSERT_EQ(command.waitValues.size(), 1U);
  EXPECT_EQ(command.waitValues[0], 0U);
  EXPECT_EQ(command.signalValueCount, 2U);
  ASSERT_EQ(command.signalValues.size(), 2U);
  EXPECT_EQ(command.signalValues[0], 0U);
  EXPECT_EQ(command.signalValues[1], 1U);
  EXPECT_EQ(completionState.submitCalls, 0);
}

TEST_F(VulkanCommandPoolTest, DependentSubmissionCarriesExactTimelineWait)
{
  auto pool = Make(2);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);

  VulkanCommandRecording producer;
  ASSERT_EQ(pool->Begin(producer, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(producer, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken producerToken;
  VulkanGpuCompletionDependency producerDependency;
  ASSERT_EQ(pool->Submit(producer, Identity(), *completion, producerToken, producerDependency),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_TRUE(producerDependency.IsValid());
  EXPECT_EQ(producerDependency.Token(), producerToken);

  VulkanCommandRecording consumer;
  ASSERT_EQ(pool->Begin(consumer, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(consumer, Identity()), VulkanCommandEndStatus::SUCCESS);
  const VulkanTimelineSemaphoreWait wait{&producerDependency,
                                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};
  VulkanCommandSubmitSynchronization synchronization;
  synchronization.timelineWaits = &wait;
  synchronization.timelineWaitCount = 1;
  VulkanCompletionToken consumerToken;
  VulkanGpuCompletionDependency consumerDependency;
  ASSERT_EQ(pool->Submit(consumer, Identity(), *completion, synchronization, consumerToken,
                         consumerDependency),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_TRUE(consumerDependency.IsValid());
  EXPECT_EQ(command.waitCount, 1U);
  ASSERT_EQ(command.waitValueCount, 1U);
  ASSERT_EQ(command.waitValues.size(), 1U);
  EXPECT_EQ(command.waitValues[0], producerToken.timelineValue);
  ASSERT_EQ(command.waitStages.size(), 1U);
  EXPECT_EQ(command.waitStages[0], VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
  EXPECT_EQ(consumerToken.timelineValue, producerToken.timelineValue + 1);
}

TEST_F(VulkanCommandPoolTest, AcceptedTransferContinuationCarriesExactWaitAndRecording)
{
  auto pool = Make(2);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording producer;
  ASSERT_EQ(pool->Begin(producer, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(producer, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  VulkanGpuCompletionDependency dependency;
  ASSERT_EQ(pool->Submit(producer, Identity(), *completion, token, dependency),
            VulkanCommandSubmitStatus::SUCCESS);
  VulkanCommandRecording consumer;
  ASSERT_EQ(pool->Begin(consumer, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(consumer, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanAcceptedTransferContinuation accepted;
  EXPECT_EQ(pool->SubmitTransferContinuation(consumer, Identity(), *completion, {}, {}, accepted),
            VulkanCommandSubmitStatus::INVALID_COMMAND);
  EXPECT_FALSE(accepted.IsValid());
  ASSERT_EQ(pool->SubmitTransferContinuation(consumer, Identity(), *completion, dependency, {},
                                            accepted), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_TRUE(accepted.IsValid());
  EXPECT_EQ(accepted.Producer(), dependency);
  EXPECT_EQ(accepted.Recording().instance, consumer.instance);
  EXPECT_GT(accepted.Consumer().Token().timelineValue, token.timelineValue);
  ASSERT_EQ(command.waitCount, 1U);
  ASSERT_EQ(command.waitValues.size(), 1U);
  EXPECT_EQ(command.waitValues[0], token.timelineValue);
  ASSERT_EQ(command.waitStages.size(), 1U);
  EXPECT_EQ(command.waitStages[0], VK_PIPELINE_STAGE_TRANSFER_BIT);
}

TEST_F(VulkanCommandPoolTest, InvalidTimelineDependencyIsRejectedBeforeQueueSubmit)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  const VulkanTimelineSemaphoreWait invalidWait{nullptr,
                                                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT};
  VulkanCommandSubmitSynchronization synchronization;
  synchronization.timelineWaits = &invalidWait;
  synchronization.timelineWaitCount = 1;
  VulkanCompletionToken token;
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion, synchronization, token),
            VulkanCommandSubmitStatus::INVALID_COMMAND);
  EXPECT_EQ(command.submitCalls, 0);
}

TEST_F(VulkanCommandPoolTest, CommandStageIdentityIsResetOnAbortAndSlotReuse)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  const VulkanCommandOrigin origin{21, 7, Identity(), true};
  VulkanCommandRecording canceled;
  ASSERT_EQ(pool->Begin(canceled, Identity(), origin,
                        KODI::UTILS::FlightVulkanCommandStage::GUI_TEXTURE_UPLOAD),
            VulkanCommandBeginStatus::SUCCESS);
  EXPECT_EQ(canceled.stage, KODI::UTILS::FlightVulkanCommandStage::GUI_TEXTURE_UPLOAD);
  ASSERT_EQ(pool->Abort(canceled, Identity()), VulkanCommandAbortStatus::SUCCESS);
  EXPECT_EQ(command.submitCalls, 0);

  VulkanCommandRecording reused;
  ASSERT_EQ(pool->Begin(reused, Identity(), origin,
                        KODI::UTILS::FlightVulkanCommandStage::GUI_PIXEL_PROBE),
            VulkanCommandBeginStatus::SUCCESS);
  EXPECT_NE(reused.instance, canceled.instance);
  EXPECT_EQ(reused.slot, canceled.slot);
  EXPECT_EQ(reused.stage, KODI::UTILS::FlightVulkanCommandStage::GUI_PIXEL_PROBE);
  EXPECT_EQ(pool->Abort(reused, Identity()), VulkanCommandAbortStatus::SUCCESS);
  EXPECT_EQ(command.submitCalls, 0);
}

TEST_F(VulkanCommandPoolTest, PendingDoesNotReclaimAndCompleteDoes)
{
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording; ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::PENDING);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::SUBMITTED_PENDING);
  completionState.counter = 1;
  EXPECT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::FREE);
}

TEST_F(VulkanCommandPoolTest, WaitCompleteReclaimsOnlyTheSubmittedSlot)
{
  auto pool = Make(2);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  completionState.waitResult = VK_SUCCESS;

  EXPECT_EQ(pool->Wait(recording, Identity(), 987), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::FREE);
  EXPECT_EQ(pool->FreeSlots(), 2U);
  EXPECT_EQ(completionState.waitedSemaphore, Semaphore);
  EXPECT_EQ(completionState.waitedValue, 1U);
  EXPECT_EQ(completionState.waitTimeout, 987U);
}

TEST_F(VulkanCommandPoolTest, WaitTimeoutRetainsPendingSlotAndExactCompletionToken)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  completionState.waitResult = VK_TIMEOUT;

  EXPECT_EQ(pool->Wait(recording, Identity(), 5), VulkanCommandPollStatus::PENDING);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::SUBMITTED_PENDING);
  EXPECT_EQ(pool->FreeSlots(), 0U);
  const auto semaphore = completionState.waitedSemaphore;
  const auto value = completionState.waitedValue;
  completionState.waitResult = VK_SUCCESS;
  EXPECT_EQ(pool->Wait(recording, Identity(), 6), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(completionState.waitedSemaphore, semaphore);
  EXPECT_EQ(completionState.waitedValue, value);
  EXPECT_EQ(value, 1U);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::FREE);
}

TEST_F(VulkanCommandPoolTest, ReclaimedSlotResetsAndReuses)
{
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording; ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  completionState.counter = 1; ASSERT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::COMPLETE);
  VulkanCommandRecording next; EXPECT_EQ(pool->Begin(next, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_EQ(command.resetCalls, 2);
}

TEST_F(VulkanCommandPoolTest, RecordingInstanceChangesWhenSameSlotAndBufferAreReused)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording first;
  ASSERT_EQ(pool->Begin(first, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(first, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(first, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  completionState.counter = 1;
  ASSERT_EQ(pool->Poll(first, Identity()), VulkanCommandPollStatus::COMPLETE);

  VulkanCommandRecording second;
  ASSERT_EQ(pool->Begin(second, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_EQ(second.slot, first.slot);
  EXPECT_EQ(second.commandBuffer, first.commandBuffer);
  EXPECT_NE(second.instance, first.instance);
  EXPECT_EQ(pool->Abort(first, Identity()), VulkanCommandAbortStatus::INVALID_RECORDING);
  EXPECT_EQ(pool->State(second.slot), VulkanCommandSlotState::RECORDING);
  EXPECT_EQ(pool->Abort(second, Identity()), VulkanCommandAbortStatus::SUCCESS);
}

TEST_F(VulkanCommandPoolTest, EveryNormalOperationRejectsAStaleRecordingInstance)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording stale;
  ASSERT_EQ(pool->Begin(stale, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Abort(stale, Identity()), VulkanCommandAbortStatus::SUCCESS);

  VulkanCommandRecording current;
  ASSERT_EQ(pool->Begin(current, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(current.slot, stale.slot);
  ASSERT_EQ(current.commandBuffer, stale.commandBuffer);
  EXPECT_NE(current.instance, stale.instance);
  EXPECT_EQ(pool->Abort(stale, Identity()), VulkanCommandAbortStatus::INVALID_RECORDING);
  EXPECT_EQ(pool->End(stale, Identity()), VulkanCommandEndStatus::INVALID_RECORDING);
  EXPECT_EQ(pool->Submit(stale, Identity(), *completion), VulkanCommandSubmitStatus::INVALID_COMMAND);
  EXPECT_EQ(pool->Poll(stale, Identity()), VulkanCommandPollStatus::INVALID_COMMAND);
  EXPECT_EQ(pool->Wait(stale, Identity(), 0), VulkanCommandPollStatus::INVALID_COMMAND);
  EXPECT_EQ(pool->State(current.slot), VulkanCommandSlotState::RECORDING);

  ASSERT_EQ(pool->End(current, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(pool->Submit(stale, Identity(), *completion), VulkanCommandSubmitStatus::INVALID_COMMAND);
  ASSERT_EQ(pool->Submit(current, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  const int waitCalls = completionState.waitCalls;
  EXPECT_EQ(pool->Poll(stale, Identity()), VulkanCommandPollStatus::INVALID_COMMAND);
  EXPECT_EQ(pool->Wait(stale, Identity(), 10), VulkanCommandPollStatus::INVALID_COMMAND);
  EXPECT_EQ(completionState.waitCalls, waitCalls);
  EXPECT_EQ(pool->State(current.slot), VulkanCommandSlotState::SUBMITTED_PENDING);
  completionState.counter = 1;
  EXPECT_EQ(pool->Poll(current, Identity()), VulkanCommandPollStatus::COMPLETE);
}

TEST_F(VulkanCommandPoolTest, ShutdownObligationForRecycledSlotIsRejected)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording first;
  ASSERT_EQ(pool->Begin(first, Identity()), VulkanCommandBeginStatus::SUCCESS);
  const auto staleObservation = pool->ObserveShutdown();
  ASSERT_EQ(staleObservation.status, VulkanCommandShutdownObservationStatus::PROGRESSABLE);
  ASSERT_EQ(staleObservation.obligations.size(), 1U);
  ASSERT_EQ(staleObservation.obligations[0].action,
            VulkanCommandShutdownAction::CANCEL_RECORDING);
  ASSERT_EQ(pool->ResolveShutdownObligation(staleObservation.obligations[0], 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);

  VulkanCommandRecording second;
  ASSERT_EQ(pool->Begin(second, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_EQ(second.slot, first.slot);
  EXPECT_EQ(second.commandBuffer, first.commandBuffer);
  EXPECT_NE(second.instance, first.instance);
  EXPECT_EQ(pool->ResolveShutdownObligation(staleObservation.obligations[0], 0),
            VulkanCommandShutdownResolveStatus::STALE_OBLIGATION);
  EXPECT_EQ(pool->State(second.slot), VulkanCommandSlotState::RECORDING);
  EXPECT_EQ(pool->Abort(second, Identity()), VulkanCommandAbortStatus::SUCCESS);
}

TEST_F(VulkanCommandPoolTest, ShutdownDiscardsExecutableWithoutSubmission)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);

  const auto observation = pool->ObserveShutdown();
  ASSERT_EQ(observation.status, VulkanCommandShutdownObservationStatus::PROGRESSABLE);
  ASSERT_EQ(observation.obligations.size(), 1U);
  EXPECT_EQ(observation.obligations[0].action,
            VulkanCommandShutdownAction::DISCARD_EXECUTABLE);
  EXPECT_EQ(pool->ResolveShutdownObligation(observation.obligations[0], 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_EQ(command.submitCalls, 0);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::FREE);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, ShutdownWaitValidatesAndConsumesTheObservedExactToken)
{
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);

  const auto observation = pool->ObserveShutdown();
  ASSERT_EQ(observation.obligations.size(), 1U);
  const auto& obligation = observation.obligations[0];
  ASSERT_EQ(obligation.action, VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION);
  ASSERT_EQ(obligation.completion.timelineValue, 1U);
  auto tampered = obligation;
  ++tampered.completion.timelineValue;
  EXPECT_EQ(pool->ResolveShutdownObligation(tampered, 100),
            VulkanCommandShutdownResolveStatus::STALE_OBLIGATION);
  EXPECT_EQ(completionState.waitCalls, 0);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::SUBMITTED_PENDING);

  completionState.waitResult = VK_SUCCESS;
  EXPECT_EQ(pool->ResolveShutdownObligation(obligation, 100),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_EQ(completionState.waitedSemaphore, Semaphore);
  EXPECT_EQ(completionState.waitedValue, 1U);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::FREE);
  EXPECT_TRUE(pool->IsQuiescent());
  EXPECT_EQ(pool->ResolveShutdownObligation(obligation, 100),
            VulkanCommandShutdownResolveStatus::STALE_OBLIGATION)
      << "duplicate completion consumption cannot release or retire the command slot twice";
}

TEST_F(VulkanCommandPoolTest, PreSubmitMarkerFailureRetainsSafeDiscardProvenance)
{
  completionState.queryResult = VK_ERROR_UNKNOWN;
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion,
                         VulkanCommandSubmitSynchronization{}, token),
            VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED);
  EXPECT_EQ(command.submitCalls, 0);

  const auto observation = pool->ObserveShutdown();
  ASSERT_EQ(observation.status, VulkanCommandShutdownObservationStatus::PROGRESSABLE);
  ASSERT_EQ(observation.obligations.size(), 1U);
  const auto& obligation = observation.obligations[0];
  EXPECT_EQ(obligation.state, VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE);
  EXPECT_EQ(obligation.action, VulkanCommandShutdownAction::DISCARD_UNSUBMITTED_FAILURE);
  EXPECT_EQ(obligation.failure.phase, VulkanCommandShutdownFailurePhase::MARKER_RESERVATION);
  EXPECT_EQ(obligation.failure.submission, VulkanCommandSubmissionDisposition::NOT_SUBMITTED);
  EXPECT_EQ(obligation.failure.markerStatus,
            VulkanCompletionIssueStatus::TIMELINE_QUERY_FAILED);
  EXPECT_EQ(pool->ResolveShutdownObligation(obligation, 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::FREE);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, PreSubmitDeviceLossDoesNotClaimCommandWasSubmitted)
{
  completionState.queryResult = VK_ERROR_DEVICE_LOST;
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);

  VulkanCompletionToken token;
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion,
                         VulkanCommandSubmitSynchronization{}, token),
            VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED);
  EXPECT_EQ(command.submitCalls, 0);
  EXPECT_EQ(token.IsValid(), false);

  const auto observation = pool->ObserveShutdown();
  ASSERT_EQ(observation.status, VulkanCommandShutdownObservationStatus::PROGRESSABLE);
  ASSERT_EQ(observation.obligations.size(), 1U);
  EXPECT_EQ(observation.obligations[0].action,
            VulkanCommandShutdownAction::DISCARD_UNSUBMITTED_FAILURE);
  EXPECT_EQ(observation.obligations[0].failure.submission,
            VulkanCommandSubmissionDisposition::NOT_SUBMITTED);
  EXPECT_EQ(observation.obligations[0].failure.markerStatus,
            VulkanCompletionIssueStatus::DEVICE_LOST);
  EXPECT_EQ(pool->ResolveShutdownObligation(observation.obligations[0], 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::FREE);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, UnsynchronizedSubmitReservesItsMarkerBeforeIssue)
{
  // A marker failure is now found before the command is issued, so the command is
  // never left executing without completion evidence.
  completionState.queryResult = VK_ERROR_UNKNOWN;
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion),
            VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED);
  EXPECT_EQ(command.submitCalls, 0);
  EXPECT_EQ(completionState.submitCalls, 0);

  const auto observation = pool->ObserveShutdown();
  ASSERT_EQ(observation.status, VulkanCommandShutdownObservationStatus::PROGRESSABLE);
  ASSERT_EQ(observation.obligations.size(), 1U);
  const auto& obligation = observation.obligations[0];
  EXPECT_EQ(obligation.action, VulkanCommandShutdownAction::DISCARD_UNSUBMITTED_FAILURE);
  EXPECT_EQ(obligation.failure.phase, VulkanCommandShutdownFailurePhase::MARKER_RESERVATION);
  EXPECT_EQ(obligation.failure.submission, VulkanCommandSubmissionDisposition::NOT_SUBMITTED);
  EXPECT_EQ(obligation.failure.markerStatus,
            VulkanCompletionIssueStatus::TIMELINE_QUERY_FAILED);
  EXPECT_EQ(pool->ResolveShutdownObligation(obligation, 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_EQ(pool->State(recording.slot), VulkanCommandSlotState::FREE);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, QueueSubmitFailureRetainsExactPerSlotResult)
{
  command.submitResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion),
            VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED);
  EXPECT_EQ(pool->LastSubmitResult(), VK_ERROR_OUT_OF_HOST_MEMORY);

  const auto observation = pool->ObserveShutdown();
  ASSERT_EQ(observation.status, VulkanCommandShutdownObservationStatus::PROGRESSABLE);
  ASSERT_EQ(observation.obligations.size(), 1U);
  const auto& obligation = observation.obligations[0];
  EXPECT_EQ(obligation.action, VulkanCommandShutdownAction::DISCARD_UNSUBMITTED_FAILURE);
  EXPECT_EQ(obligation.failure.phase, VulkanCommandShutdownFailurePhase::COMMAND_SUBMISSION);
  EXPECT_EQ(obligation.failure.submission, VulkanCommandSubmissionDisposition::NOT_SUBMITTED);
  EXPECT_EQ(obligation.failure.queueSubmitResult, VK_ERROR_OUT_OF_HOST_MEMORY);
  EXPECT_EQ(pool->ResolveShutdownObligation(obligation, 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, DeviceLossSubmissionFailureRemainsTerminal)
{
  command.submitResult = VK_ERROR_DEVICE_LOST;
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::DEVICE_LOST);

  const auto observation = pool->ObserveShutdown();
  ASSERT_EQ(observation.status, VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE);
  ASSERT_EQ(observation.obligations.size(), 1U);
  EXPECT_EQ(observation.obligations[0].failure.submission,
            VulkanCommandSubmissionDisposition::UNKNOWN);
  EXPECT_EQ(observation.obligations[0].failure.queueSubmitResult, VK_ERROR_DEVICE_LOST);
  EXPECT_EQ(pool->ResolveShutdownObligation(observation.obligations[0], 0),
            VulkanCommandShutdownResolveStatus::TERMINAL_FAILURE);
  EXPECT_FALSE(pool->IsQuiescent());
  EXPECT_FALSE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, SubmitFailureIsNonReusable)
{
  command.submitResult = VK_ERROR_DEVICE_LOST;
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording; ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::DEVICE_LOST);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE);
  EXPECT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::CAPACITY_EXHAUSTED);
}

TEST_F(VulkanCommandPoolTest, MarkerFailureIsNonReusable)
{
  completionState.queryResult = VK_ERROR_DEVICE_LOST;
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording; ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE);
}

TEST_F(VulkanCommandPoolTest, QueryFailureNeverReclaims)
{
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording; ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  completionState.queryResult = VK_ERROR_UNKNOWN;
  EXPECT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::QUERY_FAILED);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::SUBMITTED_PENDING);
}

TEST_F(VulkanCommandPoolTest, NoWaitOrPrivateCompletionResources)
{
  auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  EXPECT_EQ(completionState.createCalls, 1);
  EXPECT_EQ(pool->CanDestroy(), true);
  EXPECT_EQ(pool->State(0), VulkanCommandSlotState::FREE);
}

TEST_F(VulkanCommandPoolTest, DestructionDestroysPoolOnceWhenQuiescent)
{
  {
    auto pool = Make(1); ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  }
  EXPECT_EQ(command.destroyCalls, 1);
}

TEST_F(VulkanCommandPoolTest, NonQuiescentMoveAssignmentRefusesToOverwriteDestination)
{
  auto destination = Make(1);
  ASSERT_EQ(destination->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandRecording recording;
  ASSERT_EQ(destination->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(destination->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(destination->Submit(recording, Identity(), *completion),
            VulkanCommandSubmitStatus::SUCCESS);

  auto source = Make(1);
  ASSERT_EQ(source->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  *destination = std::move(*source);

  EXPECT_EQ(destination->State(0), VulkanCommandSlotState::SUBMITTED_PENDING);
  EXPECT_FALSE(destination->IsQuiescent());
  EXPECT_EQ(source->NativePool(), Pool);
}

TEST_F(VulkanCommandPoolTest, MovePreservesPoolAndIdentity)
{
  auto first = Make(1); ASSERT_EQ(first->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  VulkanCommandPool moved(std::move(*first));
  EXPECT_EQ(moved.NativePool(), Pool);
  VulkanCommandRecording recording;
  EXPECT_EQ(moved.Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_EQ(moved.State(0), VulkanCommandSlotState::RECORDING);
}

TEST_F(VulkanCommandPoolTest, TimestampReadRequiresExactCompletionAndCannotReadRecycledCommand)
{
  TimestampQueue();
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  ASSERT_TRUE(pool->EnableGpuTimestampsForDiagnostics());
  EXPECT_TRUE(pool->EnableGpuTimestampsForDiagnostics());
  EXPECT_EQ(command.queryCreates, 1);
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_FALSE(pool->EnableGpuTimestampsForDiagnostics());
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_EQ(command.timestampStages, (std::vector<VkPipelineStageFlagBits>{
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT}));
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::PENDING);
  EXPECT_EQ(command.queryReads, 0);
  completionState.counter = 1;
  ASSERT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(command.queryReads, 1);
  EXPECT_EQ(completionState.waitCalls, 0);
  VulkanCommandRecording next;
  ASSERT_EQ(pool->Begin(next, Identity()), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_NE(next.instance.value, recording.instance.value);
  EXPECT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::INVALID_COMMAND);
  EXPECT_EQ(command.queryReads, 1);
  EXPECT_EQ(command.queryResets, 2);
  EXPECT_EQ(command.queryIndices, (std::vector<uint32_t>{0, 0}));
  ASSERT_EQ(pool->Abort(next, Identity()), VulkanCommandAbortStatus::SUCCESS);
  pool.reset();
  EXPECT_EQ(command.queryReads, 1);
  EXPECT_EQ(command.queryDestroys, 1);
}

TEST_F(VulkanCommandPoolTest, TimestampUnavailableReadDoesNotDelayAuthoritativeCompletion)
{
  TimestampQueue();
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  ASSERT_TRUE(pool->EnableGpuTimestampsForDiagnostics());
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  command.queryReadResult = VK_NOT_READY;
  completionState.counter = 1;
  EXPECT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_TRUE(pool->IsQuiescent());
  EXPECT_EQ(command.queryReads, 1);
  EXPECT_EQ(completionState.waitCalls, 0);
  pool.reset();
  EXPECT_EQ(command.queryDestroys, 1);
}

TEST_F(VulkanCommandPoolTest, UnavailableTimestampSampleDoesNotDelayExactCommandCompletion)
{
  TimestampQueue();
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  ASSERT_TRUE(pool->EnableGpuTimestampsForDiagnostics());
  command.queryStartAvailable = 0;
  command.queryEndAvailable = 0;
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);

  completionState.counter = 1;
  EXPECT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_TRUE(pool->IsQuiescent());
  EXPECT_EQ(command.queryReads, 1);
  EXPECT_NE(command.queryReadFlags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT, 0U);
  EXPECT_EQ(command.queryReadFlags & VK_QUERY_RESULT_WAIT_BIT, 0U);
  EXPECT_EQ(completionState.waitCalls, 0);
}

TEST_F(VulkanCommandPoolTest, UnsupportedTimestampsLeaveNormalCommandLifecycleAvailable)
{
  for (const auto& [bits, period] : std::vector<std::pair<uint32_t, float>>{
      {0, 1.0F}, {65, 1.0F}, {48, 0.0F}, {48, std::numeric_limits<float>::infinity()}})
  {
    TimestampQueue(bits, period);
    auto pool = Make(1);
    ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
    EXPECT_FALSE(pool->EnableGpuTimestampsForDiagnostics());
    VulkanCommandRecording recording;
    ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
    ASSERT_EQ(pool->Abort(recording, Identity()), VulkanCommandAbortStatus::SUCCESS);
  }
  EXPECT_EQ(command.queryCreates, 0);
  EXPECT_EQ(command.timestampWrites, 0);
}

TEST_F(VulkanCommandPoolTest, TimestampAllocationFailureDoesNotChangeCommandAdmission)
{
  TimestampQueue();
  auto pool = Make(1);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  command.queryCreateResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  EXPECT_FALSE(pool->EnableGpuTimestampsForDiagnostics());
  VulkanCommandRecording recording;
  ASSERT_EQ(pool->Begin(recording, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(recording, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(recording, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  completionState.counter = 1;
  ASSERT_EQ(pool->Poll(recording, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(command.timestampWrites, 0);
  EXPECT_EQ(command.queryReads, 0);
  EXPECT_EQ(command.queryDestroys, 0);
}

TEST_F(VulkanCommandPoolTest, IndependentTimestampSlotsRetainQueriesUntilTheirOwnExactCompletion)
{
  TimestampQueue();
  auto pool = Make(2);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  ASSERT_TRUE(pool->EnableGpuTimestampsForDiagnostics());
  VulkanCommandRecording a, b;
  ASSERT_EQ(pool->Begin(a, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(a, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(a, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(b, Identity()), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(b, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(b, Identity(), *completion), VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_EQ(command.queryIndices, (std::vector<uint32_t>{0, 2}));
  completionState.counter = 1;
  EXPECT_EQ(pool->Poll(a, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(pool->Poll(b, Identity()), VulkanCommandPollStatus::PENDING);
  EXPECT_EQ(command.queryReads, 1);
  EXPECT_EQ(pool->State(b.slot), VulkanCommandSlotState::SUBMITTED_PENDING);
  completionState.counter = 2;
  EXPECT_EQ(pool->Poll(b, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_EQ(command.queryReads, 2);
  EXPECT_EQ(completionState.waitCalls, 0);
}

TEST_F(VulkanCommandPoolTest, SdrContinuationObservationPreservesIndependentMarkers)
{
  auto pool = Make(3);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  const VulkanCommandOrigin origin{21, 7, Identity(), true};
  const VulkanCommandOrigin foreign{21, 6, Identity(), true};
  using Stage = KODI::UTILS::FlightVulkanCommandStage;
  VulkanCommandRecording producer, independent, consumer;
  ASSERT_EQ(pool->Begin(producer, Identity(), origin, Stage::COMPOSITION), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(independent, Identity(), foreign), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(consumer, Identity(), origin, Stage::SDR_OUTPUT), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(producer, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(independent, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(consumer, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken a, b, c;
  ASSERT_EQ(pool->Submit(producer, Identity(), *completion, a), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(independent, Identity(), *completion, b), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(consumer, Identity(), *completion, c), VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, a, c, Stage::SDR_OUTPUT));
  EXPECT_EQ(pool->ObservePendingRuntimeCompletion(origin)->Token(), a);
  completionState.counter = b.timelineValue;
  ASSERT_EQ(pool->Poll(independent, Identity()), VulkanCommandPollStatus::COMPLETE);
  const auto continuation = pool->ObservePendingCompositionContinuation(origin, a, c, Stage::SDR_OUTPUT);
  ASSERT_TRUE(continuation);
  EXPECT_EQ(continuation->Token(), c);
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(foreign, a, c, Stage::SDR_OUTPUT));
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, c, a, Stage::SDR_OUTPUT));
  auto decorated = c;
  ++decorated.presentationGeneration;
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, a, decorated, Stage::SDR_OUTPUT));
  ASSERT_EQ(pool->Poll(producer, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, a, c, Stage::SDR_OUTPUT));
  completionState.counter = c.timelineValue;
  ASSERT_EQ(pool->Poll(consumer, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, PqContinuationObservationPreservesIndependentMarkers)
{
  auto pool = Make(3);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  const VulkanCommandOrigin origin{21, 7, Identity(), true};
  const VulkanCommandOrigin foreign{21, 6, Identity(), true};
  using Stage = KODI::UTILS::FlightVulkanCommandStage;
  VulkanCommandRecording producer, independent, consumer;
  ASSERT_EQ(pool->Begin(producer, Identity(), origin, Stage::COMPOSITION), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(independent, Identity(), foreign), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(consumer, Identity(), origin, Stage::PQ_OUTPUT), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(producer, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(independent, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(consumer, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken a, b, c;
  ASSERT_EQ(pool->Submit(producer, Identity(), *completion, a), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(independent, Identity(), *completion, b), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(consumer, Identity(), *completion, c), VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, a, c, Stage::PQ_OUTPUT));
  EXPECT_EQ(pool->ObservePendingRuntimeCompletion(origin)->Token(), a);
  completionState.counter = b.timelineValue;
  ASSERT_EQ(pool->Poll(independent, Identity()), VulkanCommandPollStatus::COMPLETE);
  const auto continuation = pool->ObservePendingCompositionContinuation(origin, a, c, Stage::PQ_OUTPUT);
  ASSERT_TRUE(continuation);
  EXPECT_EQ(continuation->Token(), c);
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, a, c, Stage::SDR_OUTPUT));
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, a, c, Stage::COMPOSITION));
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(foreign, a, c, Stage::PQ_OUTPUT));
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, c, a, Stage::PQ_OUTPUT));
  auto decorated = c;
  ++decorated.presentationGeneration;
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, a, decorated, Stage::PQ_OUTPUT));
  ASSERT_EQ(pool->Poll(producer, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_FALSE(pool->ObservePendingCompositionContinuation(origin, a, c, Stage::PQ_OUTPUT));
  completionState.counter = c.timelineValue;
  ASSERT_EQ(pool->Poll(consumer, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, RuntimeCompletionObservationUsesAcceptedMarkersInTimelineOrder)
{
  auto pool = Make(4);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  const VulkanCommandOrigin current{21, 7, Identity(), true};
  const VulkanCommandOrigin predecessor{21, 6, Identity(), true};
  VulkanCommandRecording firstSlot, secondSlot, foreign, recording;
  ASSERT_EQ(pool->Begin(firstSlot, Identity(), current), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(secondSlot, Identity(), current), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(foreign, Identity(), predecessor), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(recording, Identity(), current), VulkanCommandBeginStatus::SUCCESS);
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion(current));
  ASSERT_EQ(pool->End(foreign, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(firstSlot, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(secondSlot, Identity()), VulkanCommandEndStatus::SUCCESS);
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion(current));

  VulkanCompletionToken oldToken, firstToken, secondToken;
  ASSERT_EQ(pool->Submit(foreign, Identity(), *completion, oldToken),
            VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion(current));
  // Submit slot 1 before slot 0: slot order is not execution order.
  ASSERT_EQ(pool->Submit(secondSlot, Identity(), *completion, firstToken),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(firstSlot, Identity(), *completion, secondToken),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_LT(oldToken.timelineValue, firstToken.timelineValue);
  ASSERT_LT(firstToken.timelineValue, secondToken.timelineValue);
  const auto queries = completionState.queryCalls;
  const auto waits = completionState.waitCalls;
  const auto submits = command.submitCalls;
  const auto first = pool->ObservePendingRuntimeCompletion(current);
  ASSERT_TRUE(first);
  EXPECT_EQ(first->Token(), firstToken);
  const auto old = pool->ObservePendingRuntimeCompletion(predecessor);
  ASSERT_TRUE(old);
  EXPECT_EQ(old->Token(), oldToken);
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion({22, 7, Identity(), true}));
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion({21, 7, Identity(20), true}));
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion({21, 7, Identity(), false}));
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion({}));
  EXPECT_EQ(completionState.queryCalls, queries);
  EXPECT_EQ(completionState.waitCalls, waits);
  EXPECT_EQ(command.submitCalls, submits);

  completionState.counter = secondToken.timelineValue;
  // Observing a signalled dependency does not reclaim its command.
  EXPECT_EQ(pool->ObservePendingRuntimeCompletion(current), first);
  ASSERT_EQ(pool->Poll(secondSlot, Identity()), VulkanCommandPollStatus::COMPLETE);
  const auto second = pool->ObservePendingRuntimeCompletion(current);
  ASSERT_TRUE(second);
  EXPECT_EQ(second->Token(), secondToken);
  ASSERT_EQ(pool->Poll(firstSlot, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion(current));
  ASSERT_EQ(pool->Poll(foreign, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion(predecessor));
  EXPECT_EQ(pool->Abort(recording, Identity()), VulkanCommandAbortStatus::SUCCESS);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, ObservedHeadDoesNotHideLaterUnsignalledRuntimeWake)
{
  auto pool = Make(4);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  const VulkanCommandOrigin current{21, 7, Identity(), true};
  const VulkanCommandOrigin foreign{21, 6, Identity(), true};
  VulkanCommandRecording first, other, middle, last;
  ASSERT_EQ(pool->Begin(first, Identity(), current), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(other, Identity(), foreign), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(middle, Identity(), current), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(last, Identity(), current), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(first, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(other, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(middle, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(last, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken a, b, c, d;
  ASSERT_EQ(pool->Submit(first, Identity(), *completion, a), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(other, Identity(), *completion, b), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(middle, Identity(), *completion, c), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(last, Identity(), *completion, d), VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_FALSE(pool->ObserveNextRuntimeWakeAfter(current, a));
  completionState.counter = a.timelineValue;
  const auto next = pool->ObserveNextRuntimeWakeAfter(current, a);
  ASSERT_TRUE(next);
  EXPECT_EQ(next->Token(), c);
  EXPECT_FALSE(pool->ObserveNextRuntimeWakeAfter(current, b));
  EXPECT_FALSE(pool->ObserveNextRuntimeWakeAfter(foreign, a));
  EXPECT_FALSE(pool->ObserveNextRuntimeWakeAfter(current, c));
  completionState.counter = c.timelineValue;
  const auto later = pool->ObserveNextRuntimeWakeAfter(current, a);
  ASSERT_TRUE(later);
  EXPECT_EQ(later->Token(), d);
  // Wake selection must not consume or reorder the original head.
  ASSERT_TRUE(pool->ObservePendingRuntimeCompletion(current));
  EXPECT_EQ(pool->ObservePendingRuntimeCompletion(current)->Token(), a);
  EXPECT_EQ(pool->State(first.slot), VulkanCommandSlotState::SUBMITTED_PENDING);
  EXPECT_EQ(pool->State(middle.slot), VulkanCommandSlotState::SUBMITTED_PENDING);
  completionState.queryResult = VK_ERROR_DEVICE_LOST;
  EXPECT_FALSE(pool->ObserveNextRuntimeWakeAfter(current, a));
  completionState.queryResult = VK_SUCCESS;
  completionState.counter = d.timelineValue;
  EXPECT_FALSE(pool->ObserveNextRuntimeWakeAfter(current, a));
  ASSERT_EQ(pool->Poll(first, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_FALSE(pool->ObserveNextRuntimeWakeAfter(current, a));
  ASSERT_EQ(pool->Poll(other, Identity()), VulkanCommandPollStatus::COMPLETE);
  ASSERT_EQ(pool->Poll(middle, Identity()), VulkanCommandPollStatus::COMPLETE);
  ASSERT_EQ(pool->Poll(last, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, RuntimeCompletionObservationRejectsUnacceptedSubmission)
{
  auto pool = Make(2);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  const VulkanCommandOrigin current{21, 7, Identity(), true};
  VulkanCommandRecording accepted, rejected;
  ASSERT_EQ(pool->Begin(accepted, Identity(), current), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->Begin(rejected, Identity(), current), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(accepted, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->End(rejected, Identity()), VulkanCommandEndStatus::SUCCESS);
  VulkanCompletionToken token;
  ASSERT_EQ(pool->Submit(accepted, Identity(), *completion, token),
            VulkanCommandSubmitStatus::SUCCESS);
  command.submitResult = VK_ERROR_OUT_OF_HOST_MEMORY;
  VulkanCompletionToken failedToken;
  EXPECT_EQ(pool->Submit(rejected, Identity(), *completion,
                         VulkanCommandSubmitSynchronization{}, failedToken),
            VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED);
  ASSERT_EQ(pool->State(rejected.slot), VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE);
  const auto pending = pool->ObservePendingRuntimeCompletion(current);
  ASSERT_TRUE(pending);
  EXPECT_EQ(pending->Token(), token);
  completionState.counter = token.timelineValue;
  ASSERT_EQ(pool->Poll(accepted, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_FALSE(pool->ObservePendingRuntimeCompletion(current));
  // Failed evidence remains a lifecycle obligation, never an accepted completion.
  const auto shutdown = pool->ObserveShutdown();
  ASSERT_EQ(shutdown.obligations.size(), 1U);
  EXPECT_EQ(shutdown.obligations[0].instance, rejected.instance);
  EXPECT_EQ(pool->ResolveShutdownObligation(shutdown.obligations[0], 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_TRUE(pool->IsQuiescent());
}

TEST_F(VulkanCommandPoolTest, RuntimeCompletionObservationSurvivesMoveAndExactSlotReuse)
{
  auto pool = Make(2);
  ASSERT_EQ(pool->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  const VulkanCommandOrigin origin{21, 7, Identity(), true};
  VulkanCommandRecording first, second;
  VulkanCompletionToken firstToken, secondToken;
  ASSERT_EQ(pool->Begin(first, Identity(), origin), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(pool->End(first, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(pool->Submit(first, Identity(), *completion, firstToken),
            VulkanCommandSubmitStatus::SUCCESS);
  VulkanCommandPool moved(std::move(*pool));
  ASSERT_TRUE(moved.ObservePendingRuntimeCompletion(origin));
  EXPECT_EQ(moved.ObservePendingRuntimeCompletion(origin)->Token(), firstToken);
  completionState.counter = firstToken.timelineValue;
  ASSERT_EQ(moved.Poll(first, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_FALSE(moved.ObservePendingRuntimeCompletion(origin));
  ASSERT_EQ(moved.Begin(second, Identity(), origin), VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(second.slot, first.slot);
  ASSERT_NE(second.instance, first.instance);
  ASSERT_EQ(moved.End(second, Identity()), VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(moved.Submit(second, Identity(), *completion, VulkanCommandSubmitSynchronization{},
                         secondToken), VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_TRUE(moved.ObservePendingRuntimeCompletion(origin));
  EXPECT_EQ(moved.ObservePendingRuntimeCompletion(origin)->Token(), secondToken);
  EXPECT_EQ(moved.Poll(first, Identity()), VulkanCommandPollStatus::INVALID_COMMAND);
  completionState.counter = secondToken.timelineValue;
  EXPECT_EQ(moved.Poll(second, Identity()), VulkanCommandPollStatus::COMPLETE);
  EXPECT_FALSE(moved.ObservePendingRuntimeCompletion(origin));
  EXPECT_TRUE(moved.IsQuiescent());
}
