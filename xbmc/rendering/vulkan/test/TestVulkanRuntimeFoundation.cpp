#include "rendering/vulkan/VulkanRuntimeFoundation.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace KODI::RENDERING;
using namespace KODI::RENDERING::VULKAN;

namespace KODI::RENDERING::VULKAN
{
class VulkanRuntimeFoundationTestAccess
{
public:
  static void Install(VulkanRuntimeFoundation& foundation,
                      std::unique_ptr<VulkanInstance> instance,
                      std::unique_ptr<VulkanDevice> device,
                      std::unique_ptr<VulkanCompletionAuthority> completion,
                      std::unique_ptr<VulkanCommandPool> commands,
                      std::unique_ptr<VulkanDeferredRetirement> retirement)
  {
    foundation.m_instance = std::move(instance);
    foundation.m_device = std::move(device);
    foundation.m_completion = std::move(completion);
    foundation.m_commands = std::move(commands);
    foundation.m_retirement = std::move(retirement);
  }

};
} // namespace KODI::RENDERING::VULKAN

namespace
{
const VkInstance Instance = reinterpret_cast<VkInstance>(0x10);
const VkPhysicalDevice PhysicalDevice = reinterpret_cast<VkPhysicalDevice>(0x20);
const VkDevice Device = reinterpret_cast<VkDevice>(0x30);
const VkQueue Queue = reinterpret_cast<VkQueue>(0x40);
const VkCommandPool CommandPool = reinterpret_cast<VkCommandPool>(0x50);
const VkSemaphore Semaphore = reinterpret_cast<VkSemaphore>(0x60);
const std::vector<VkCommandBuffer> CommandBuffers{
    reinterpret_cast<VkCommandBuffer>(0x70), reinterpret_cast<VkCommandBuffer>(0x71),
    reinterpret_cast<VkCommandBuffer>(0x72), reinterpret_cast<VkCommandBuffer>(0x73)};

GraphicsExecutionContextIdentity Identity(uint64_t generation = 19)
{
  return {GraphicsBackendType::VULKAN, GraphicsPhysicalDeviceIdentity{7}, generation};
}

struct FakeState
{
  VkResult waitIdleResult{VK_SUCCESS};
  VkResult queryResult{VK_SUCCESS};
  uint64_t counter{};
  int waitIdleCalls{};
  int queueSubmitCalls{};
  VkResult queueSubmitResult{VK_SUCCESS};
  int markerSubmitCalls{};
  int abandonedItems{};
  bool deviceAlive{true}, queryAlive{false}, trackTimestampDeviceLifetime{false};
  int queryReads{};
  std::vector<std::string> events;
};

FakeState* g_state{};

VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance, const VkAllocationCallbacks*)
{
  g_state->events.emplace_back("instance");
}

VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice, const VkAllocationCallbacks*)
{
  if (g_state->trackTimestampDeviceLifetime)
  {
    EXPECT_TRUE(g_state->deviceAlive);
    EXPECT_FALSE(g_state->queryAlive);
  }
  g_state->deviceAlive = false;
  g_state->events.emplace_back("device");
}

VKAPI_ATTR VkResult VKAPI_CALL WaitIdle(VkDevice device)
{
  EXPECT_NE(device, VK_NULL_HANDLE);
  ++g_state->waitIdleCalls;
  return g_state->waitIdleResult;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateCommandPool(VkDevice,
                                                  const VkCommandPoolCreateInfo*,
                                                  const VkAllocationCallbacks*,
                                                  VkCommandPool* pool)
{
  *pool = CommandPool;
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyCommandPool(VkDevice device,
                                               VkCommandPool pool,
                                               const VkAllocationCallbacks*)
{
  EXPECT_EQ(device, Device);
  EXPECT_EQ(pool, CommandPool);
  g_state->events.emplace_back("command_pool");
}

VKAPI_ATTR VkResult VKAPI_CALL AllocateCommandBuffers(VkDevice,
                                                       const VkCommandBufferAllocateInfo* info,
                                                       VkCommandBuffer* buffers)
{
  if (info->commandBufferCount > CommandBuffers.size())
    return VK_ERROR_OUT_OF_HOST_MEMORY;
  std::copy_n(CommandBuffers.begin(), info->commandBufferCount, buffers);
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL ResetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags)
{
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer,
                                                   const VkCommandBufferBeginInfo*)
{
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL EndCommandBuffer(VkCommandBuffer)
{
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL SubmitCommand(VkQueue queue,
                                              uint32_t count,
                                              const VkSubmitInfo*,
                                              VkFence)
{
  EXPECT_EQ(queue, Queue);
  EXPECT_EQ(count, 1U);
  ++g_state->queueSubmitCalls;
  return g_state->queueSubmitResult;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice,
                                                const VkSemaphoreCreateInfo*,
                                                const VkAllocationCallbacks*,
                                                VkSemaphore* semaphore)
{
  *semaphore = Semaphore;
  return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice device,
                                             VkSemaphore semaphore,
                                             const VkAllocationCallbacks*)
{
  EXPECT_EQ(device, Device);
  EXPECT_EQ(semaphore, Semaphore);
  g_state->events.emplace_back("semaphore");
}

VKAPI_ATTR VkResult VKAPI_CALL SubmitMarker(VkQueue,
                                             uint32_t,
                                             const VkSubmitInfo*,
                                             VkFence)
{
  ++g_state->markerSubmitCalls;
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL GetCounter(VkDevice, VkSemaphore, uint64_t* value)
{
  *value = g_state->counter;
  return g_state->queryResult;
}

VKAPI_ATTR VkResult VKAPI_CALL WaitSemaphores(VkDevice,
                                               const VkSemaphoreWaitInfo*,
                                               uint64_t)
{
  return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateQueries(VkDevice device, const VkQueryPoolCreateInfo*,
    const VkAllocationCallbacks*, VkQueryPool* pool)
{
  EXPECT_EQ(device, Device); EXPECT_TRUE(g_state->deviceAlive);
  EXPECT_FALSE(g_state->queryAlive); g_state->queryAlive = true;
  g_state->trackTimestampDeviceLifetime = true;
  *pool = reinterpret_cast<VkQueryPool>(0x81); return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyQueries(VkDevice device, VkQueryPool, const VkAllocationCallbacks*)
{
  EXPECT_EQ(device, Device); EXPECT_TRUE(g_state->deviceAlive); EXPECT_TRUE(g_state->queryAlive);
  g_state->queryAlive = false; g_state->events.emplace_back("query_pool");
}
VKAPI_ATTR void VKAPI_CALL ResetQueries(VkCommandBuffer, VkQueryPool, uint32_t, uint32_t)
{ EXPECT_TRUE(g_state->deviceAlive); EXPECT_TRUE(g_state->queryAlive); }
VKAPI_ATTR void VKAPI_CALL Timestamp(VkCommandBuffer, VkPipelineStageFlagBits, VkQueryPool, uint32_t)
{ EXPECT_TRUE(g_state->deviceAlive); EXPECT_TRUE(g_state->queryAlive); }
VKAPI_ATTR VkResult VKAPI_CALL ReadQueries(VkDevice, VkQueryPool, uint32_t, uint32_t,
    size_t, void*, VkDeviceSize, VkQueryResultFlags)
{ ++g_state->queryReads; EXPECT_TRUE(g_state->deviceAlive); return VK_NOT_READY; }

VulkanCommandNativeApi CommandApi()
{
  return {CreateCommandPool, DestroyCommandPool, AllocateCommandBuffers, ResetCommandBuffer,
          BeginCommandBuffer, EndCommandBuffer, SubmitCommand,
          CreateQueries, DestroyQueries, ResetQueries, Timestamp, ReadQueries};
}

VulkanCompletionApi CompletionApi()
{
  return {CreateSemaphore, DestroySemaphore, SubmitMarker, GetCounter, WaitSemaphores};
}

struct RetirementProbe final : VulkanDeferredRetirementItem
{
  explicit RetirementProbe(FakeState& state) : state(state) {}
  ~RetirementProbe() override { state.events.emplace_back("retirement"); }
  void AbandonForDeviceTeardown() noexcept override { ++state.abandonedItems; }
  FakeState& state;
};

struct HostRetirementProbe final : VulkanDeferredRetirementItem
{
  HostRetirementProbe(FakeState& state, bool& ready, int& attempts) noexcept
    : state(state), ready(ready), attempts(attempts)
  {
  }
  ~HostRetirementProbe() override { state.events.emplace_back("host_retirement"); }
  bool PrepareForDestruction() noexcept override
  {
    ++attempts;
    return ready;
  }
  void AbandonForDeviceTeardown() noexcept override { ++state.abandonedItems; }
  FakeState& state;
  bool& ready;
  int& attempts;
};

struct FoundationFixture
{
  std::unique_ptr<VulkanRuntimeFoundation> foundation;
  GraphicsExecutionContextIdentity identity;
};

FoundationFixture MakeFoundation(FakeState& state, std::size_t commandCapacity = 1,
                                 uint64_t generation = 19, bool gpuTiming = false)
{
  g_state = &state;
  FoundationFixture fixture;
  fixture.identity = Identity(generation);
  fixture.foundation = std::make_unique<VulkanRuntimeFoundation>();

  auto instance = std::make_unique<VulkanInstance>(Instance, DestroyInstance);
  std::vector<VulkanDeviceQueueFamily> families;
  if (gpuTiming)
  {
    VulkanDeviceQueueFamily family{};
    family.familyIndex = 3; family.createdQueueCount = 1;
    family.queueFlags = VK_QUEUE_GRAPHICS_BIT; family.createdQueues = {Queue};
    family.timestampValidBits = 48;
    families.push_back(family);
  }
  auto device = std::make_unique<VulkanDevice>(
      Instance, PhysicalDevice, Device, DestroyDevice, 3, 3, Queue, Queue, fixture.identity,
      std::vector<std::string>{}, UINT64_MAX, VulkanDynamicRenderingCommands{}, VK_API_VERSION_1_3,
      WaitIdle, std::shared_ptr<const VulkanEnabledFeatureChain>{}, families, gpuTiming ? 2.5F : 0.0F);
  auto completion = std::make_unique<VulkanCompletionAuthority>(
      Device, device->QueueAuthority(), fixture.identity, VulkanQueueCoordinate{3, 0}, UINT64_MAX,
      CompletionApi());
  EXPECT_EQ(completion->Initialize(), VulkanCompletionCreateStatus::SUCCESS);
  auto commands = std::make_unique<VulkanCommandPool>(
      Device, device->QueueAuthority(), fixture.identity, VulkanQueueCoordinate{3, 0},
      commandCapacity, CommandApi());
  EXPECT_EQ(commands->Initialize(), VulkanCommandPoolCreateStatus::SUCCESS);
  auto retirement = std::make_unique<VulkanDeferredRetirement>(*completion);

  VulkanRuntimeFoundationTestAccess::Install(
      *fixture.foundation, std::move(instance), std::move(device), std::move(completion),
      std::move(commands), std::move(retirement));
  return fixture;
}

//! Leave a command whose issue is uncertain: the queue reports an ambiguous error
//! for the one submission that carries both the command and its completion marker.
bool SubmitWithUncertainIssue(VulkanRuntimeFoundation& foundation,
                              const GraphicsExecutionContextIdentity& identity,
                              std::size_t slot)
{
  VulkanCommandRecording recording;
  if (foundation.Commands().Begin(recording, identity) != VulkanCommandBeginStatus::SUCCESS ||
      recording.slot != slot ||
      foundation.Commands().End(recording, identity) != VulkanCommandEndStatus::SUCCESS)
    return false;
  g_state->queueSubmitResult = VK_ERROR_UNKNOWN;
  const auto status = foundation.Commands().Submit(recording, identity, foundation.Completion());
  g_state->queueSubmitResult = VK_SUCCESS;
  return status == VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED;
}
} // namespace

TEST(VulkanRuntimeFoundationTest, RejectsMissingWaylandDisplayBeforeNativeCreation)
{
  VulkanRuntimeFoundationInput input;
  input.commandCapacity = 32;

  const auto [status, foundation] = VulkanRuntimeFoundation::Create(input);

  EXPECT_EQ(status, VulkanRuntimeFoundationStatus::INVALID_INPUT);
  EXPECT_EQ(foundation, nullptr);
}

TEST(VulkanRuntimeFoundationTest, MissingCommandPoolIsNotReportedAsQuiescent)
{
  VulkanRuntimeFoundation foundation;
  const auto observation = foundation.ObserveShutdown();
  EXPECT_EQ(observation.status, VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE);
  EXPECT_FALSE(observation.commandPoolAvailable);
  EXPECT_FALSE(foundation.IsQuiescent());
}

TEST(VulkanRuntimeFoundationTest, WrongDeviceAuthorityIsRejectedWithoutMutation)
{
  FakeState state;
  g_state = &state;
  auto target = MakeFoundation(state);
  VulkanDevice other(Instance, PhysicalDevice, reinterpret_cast<VkDevice>(0x31), nullptr, 3, 3,
                     reinterpret_cast<VkQueue>(0x41), reinterpret_cast<VkQueue>(0x41),
                     Identity(20), {}, UINT64_MAX, {}, VK_API_VERSION_1_3, WaitIdle);
  auto attempt = other.EstablishTerminalTeardownAuthority();
  ASSERT_TRUE(attempt.authority.has_value());

  EXPECT_FALSE(target.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_TRUE(attempt.authority->IsValid());
  EXPECT_FALSE(target.foundation->Device().QueueAuthority().IsClosedForTerminalTeardown());
  EXPECT_NE(target.foundation->Commands().NativePool(), VK_NULL_HANDLE);
  EXPECT_TRUE(target.foundation->IsQuiescent());
  target.foundation.reset();
  g_state = nullptr;
}

TEST(VulkanRuntimeFoundationTest, PriorDeviceGenerationAuthorityIsRejected)
{
  FakeState state;
  g_state = &state;
  auto target = MakeFoundation(state, 1, 29);
  VulkanDevice previous(Instance, PhysicalDevice, Device, nullptr, 3, 3, Queue, Queue,
                       Identity(28), {}, UINT64_MAX, {}, VK_API_VERSION_1_3, WaitIdle);
  auto attempt = previous.EstablishTerminalTeardownAuthority();
  ASSERT_TRUE(attempt.authority.has_value());

  EXPECT_FALSE(target.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_TRUE(attempt.authority->IsValid());
  EXPECT_NE(target.foundation->Device().ExecutionContext(),
            attempt.authority->ExecutionContext());
  EXPECT_NE(target.foundation->Commands().NativePool(), VK_NULL_HANDLE);
  target.foundation.reset();
  g_state = nullptr;
}

TEST(VulkanRuntimeFoundationTest, HealthyShutdownUsesExactResolutionWithoutDeviceWait)
{
  FakeState state;
  g_state = &state;
  auto fixture = MakeFoundation(state);
  VulkanCommandRecording recording;
  ASSERT_EQ(fixture.foundation->Commands().Begin(recording, fixture.identity),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(fixture.foundation->Commands().Abort(recording, fixture.identity),
            VulkanCommandAbortStatus::SUCCESS);

  VulkanCommandRecording submitted;
  ASSERT_EQ(fixture.foundation->Commands().Begin(submitted, fixture.identity),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(fixture.foundation->Commands().End(submitted, fixture.identity),
            VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(fixture.foundation->Commands().Submit(submitted, fixture.identity,
                                                  fixture.foundation->Completion()),
            VulkanCommandSubmitStatus::SUCCESS);
  EXPECT_EQ(fixture.foundation->Commands().State(submitted.slot),
            VulkanCommandSlotState::SUBMITTED_PENDING);
  ASSERT_EQ(fixture.foundation->Commands().Wait(submitted, fixture.identity, 100),
            VulkanCommandPollStatus::COMPLETE);
  ASSERT_TRUE(fixture.foundation->IsQuiescent());

  fixture.foundation.reset();

  EXPECT_EQ(state.waitIdleCalls, 0);
  EXPECT_EQ(state.events,
            (std::vector<std::string>{"command_pool", "semaphore", "device", "instance"}));
  g_state = nullptr;
}

TEST(VulkanRuntimeFoundationTest, TerminalAuthorityDestroysInOrderWithoutFakingQuiescence)
{
  FakeState state;
  g_state = &state;
  auto fixture = MakeFoundation(state);
  ASSERT_TRUE(SubmitWithUncertainIssue(*fixture.foundation, fixture.identity, 0));
  ASSERT_EQ(state.queueSubmitCalls, 1);
  ASSERT_EQ(state.markerSubmitCalls, 0);
  ASSERT_EQ(fixture.foundation->Commands().State(0),
            VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE);
  ASSERT_FALSE(fixture.foundation->IsQuiescent());
  ASSERT_TRUE(fixture.foundation->Retirement().RetainWithoutCompletion(
      std::make_unique<RetirementProbe>(state)));

  auto attempt = fixture.foundation->Device().EstablishTerminalTeardownAuthority();
  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  ASSERT_EQ(attempt.result, VK_SUCCESS);
  ASSERT_TRUE(attempt.authority.has_value());
  EXPECT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN);
  state.events.clear();

  ASSERT_TRUE(fixture.foundation->PrepareRetirementForTerminalTeardown(*attempt.authority));
  EXPECT_EQ(state.events, (std::vector<std::string>{"retirement"}));
  EXPECT_EQ(state.abandonedItems, 0);
  ASSERT_TRUE(fixture.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_FALSE(attempt.authority->IsValid());
  EXPECT_EQ(fixture.foundation->Retirement().PendingCount(), 0U);
  EXPECT_EQ(fixture.foundation->Commands().NativePool(), VK_NULL_HANDLE);
  EXPECT_EQ(fixture.foundation->Commands().State(0),
            VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE);
  EXPECT_FALSE(fixture.foundation->Commands().IsQuiescent());
  EXPECT_FALSE(fixture.foundation->IsQuiescent());
  VulkanCommandRecording recording;
  EXPECT_EQ(fixture.foundation->Commands().Begin(recording, fixture.identity),
            VulkanCommandBeginStatus::NOT_INITIALIZED);
  EXPECT_FALSE(fixture.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_EQ(state.events, (std::vector<std::string>{"retirement", "command_pool"}));

  fixture.foundation.reset();
  EXPECT_EQ(state.events, (std::vector<std::string>{"retirement", "command_pool", "semaphore",
                                                    "device", "instance"}));
  EXPECT_EQ(state.abandonedItems, 0);
  g_state = nullptr;
}

TEST(VulkanRuntimeFoundationTest, TerminalIdleAuthorityRetainsUnreadyHostResources)
{
  FakeState state;
  g_state = &state;
  auto fixture = MakeFoundation(state);
  bool ready = false;
  int attempts{};
  ASSERT_TRUE(fixture.foundation->Retirement().RetainWithoutCompletion(
      std::make_unique<HostRetirementProbe>(state, ready, attempts)));
  auto attempt = fixture.foundation->Device().EstablishTerminalTeardownAuthority();
  ASSERT_TRUE(attempt.authority.has_value());
  ASSERT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_IDLE_PROVEN);
  state.events.clear();
  EXPECT_FALSE(fixture.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_TRUE(attempt.authority->IsValid());
  EXPECT_EQ(attempts, 1);
  EXPECT_EQ(fixture.foundation->Retirement().PendingCount(), 1U);
  EXPECT_NE(fixture.foundation->Commands().NativePool(), VK_NULL_HANDLE);
  EXPECT_TRUE(state.events.empty());
  ready = true;
  ASSERT_TRUE(fixture.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_FALSE(attempt.authority->IsValid());
  EXPECT_EQ(attempts, 2);
  EXPECT_EQ(fixture.foundation->Retirement().PendingCount(), 0U);
  EXPECT_EQ(state.events, (std::vector<std::string>{"host_retirement", "command_pool"}));
  EXPECT_EQ(state.abandonedItems, 0);
  fixture.foundation.reset();
  g_state = nullptr;
}

TEST(VulkanRuntimeFoundationTest, TerminalDeviceLossBypassesHostReadiness)
{
  FakeState state;
  state.waitIdleResult = VK_ERROR_DEVICE_LOST;
  g_state = &state;
  auto fixture = MakeFoundation(state);
  bool ready = false;
  int attempts{};
  ASSERT_TRUE(fixture.foundation->Retirement().RetainWithoutCompletion(
      std::make_unique<HostRetirementProbe>(state, ready, attempts)));
  auto attempt = fixture.foundation->Device().EstablishTerminalTeardownAuthority();
  ASSERT_TRUE(attempt.authority.has_value());
  ASSERT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN);
  ASSERT_TRUE(fixture.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_EQ(attempts, 0);
  EXPECT_EQ(state.abandonedItems, 1);
  EXPECT_EQ(fixture.foundation->Retirement().PendingCount(), 0U);
  fixture.foundation.reset();
  g_state = nullptr;
}

TEST(VulkanRuntimeFoundationTest, DeviceLostAuthorityPreservesTerminalFailureProvenance)
{
  FakeState state;
  state.waitIdleResult = VK_ERROR_DEVICE_LOST;
  g_state = &state;
  auto fixture = MakeFoundation(state);
  ASSERT_TRUE(SubmitWithUncertainIssue(*fixture.foundation, fixture.identity, 0));
  ASSERT_TRUE(fixture.foundation->Retirement().RetainWithoutCompletion(
      std::make_unique<RetirementProbe>(state)));
  auto attempt = fixture.foundation->Device().EstablishTerminalTeardownAuthority();
  ASSERT_EQ(attempt.status, VulkanDeviceTerminalTeardownStatus::AUTHORIZED);
  ASSERT_EQ(attempt.result, VK_ERROR_DEVICE_LOST);
  ASSERT_TRUE(attempt.authority.has_value());
  EXPECT_EQ(attempt.authority->Disposition(),
            VulkanTerminalDeviceTeardownDisposition::DEVICE_LOST_PROVEN);
  ASSERT_TRUE(fixture.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_EQ(state.abandonedItems, 1);
  EXPECT_EQ(fixture.foundation->Commands().State(0),
            VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE);
  EXPECT_FALSE(fixture.foundation->Commands().IsQuiescent());
  fixture.foundation.reset();
  EXPECT_EQ(state.events, (std::vector<std::string>{"retirement", "command_pool", "semaphore",
                                                    "device", "instance"}));
  g_state = nullptr;
}

TEST(VulkanRuntimeFoundationTest, MixedSlotsResolveHealthyObligationsBeforeTerminalConsumption)
{
  FakeState state;
  g_state = &state;
  auto fixture = MakeFoundation(state, 4);

  VulkanCommandRecording recordingSlot;
  ASSERT_EQ(fixture.foundation->Commands().Begin(recordingSlot, fixture.identity),
            VulkanCommandBeginStatus::SUCCESS);
  VulkanCommandRecording executableSlot;
  ASSERT_EQ(fixture.foundation->Commands().Begin(executableSlot, fixture.identity),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(fixture.foundation->Commands().End(executableSlot, fixture.identity),
            VulkanCommandEndStatus::SUCCESS);

  VulkanCommandRecording pendingSlot;
  ASSERT_EQ(fixture.foundation->Commands().Begin(pendingSlot, fixture.identity),
            VulkanCommandBeginStatus::SUCCESS);
  ASSERT_EQ(fixture.foundation->Commands().End(pendingSlot, fixture.identity),
            VulkanCommandEndStatus::SUCCESS);
  ASSERT_EQ(fixture.foundation->Commands().Submit(pendingSlot, fixture.identity,
                                                  fixture.foundation->Completion()),
            VulkanCommandSubmitStatus::SUCCESS);
  ASSERT_EQ(fixture.foundation->Commands().State(pendingSlot.slot),
            VulkanCommandSlotState::SUBMITTED_PENDING);

  ASSERT_TRUE(SubmitWithUncertainIssue(*fixture.foundation, fixture.identity, 3));

  const auto observation = fixture.foundation->ObserveShutdown();
  ASSERT_EQ(observation.status, VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE);
  ASSERT_EQ(observation.obligations.size(), 4U);
  EXPECT_EQ(observation.obligations[0].action, VulkanCommandShutdownAction::CANCEL_RECORDING);
  EXPECT_EQ(observation.obligations[1].action,
            VulkanCommandShutdownAction::DISCARD_EXECUTABLE);
  EXPECT_EQ(observation.obligations[2].action,
            VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION);
  EXPECT_EQ(observation.obligations[3].action, VulkanCommandShutdownAction::TERMINAL_FAILURE);
  EXPECT_EQ(fixture.foundation->Commands().ResolveShutdownObligation(
                observation.obligations[0], 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_EQ(fixture.foundation->Commands().ResolveShutdownObligation(
                observation.obligations[1], 0),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_EQ(fixture.foundation->Commands().ResolveShutdownObligation(
                observation.obligations[2], 100),
            VulkanCommandShutdownResolveStatus::RESOLVED);
  EXPECT_EQ(fixture.foundation->Commands().State(0), VulkanCommandSlotState::FREE);
  EXPECT_EQ(fixture.foundation->Commands().State(1), VulkanCommandSlotState::FREE);
  EXPECT_EQ(fixture.foundation->Commands().State(2), VulkanCommandSlotState::FREE);
  EXPECT_EQ(fixture.foundation->Commands().State(3),
            VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE);
  EXPECT_FALSE(fixture.foundation->IsQuiescent());

  auto attempt = fixture.foundation->Device().EstablishTerminalTeardownAuthority();
  ASSERT_TRUE(attempt.authority.has_value());
  ASSERT_TRUE(fixture.foundation->ConsumeTerminalTeardownAuthority(*attempt.authority));
  EXPECT_FALSE(fixture.foundation->IsQuiescent());
  fixture.foundation.reset();
  EXPECT_EQ(state.events, (std::vector<std::string>{"command_pool", "semaphore", "device",
                                                    "instance"}));
  g_state = nullptr;
}

TEST(VulkanRuntimeFoundationTest, TimestampPoolTerminalRetirementPrecedesDeviceWithoutFakeCompletion)
{
  for (const auto idleResult : {VK_SUCCESS, VK_ERROR_DEVICE_LOST})
  {
    FakeState state; g_state = &state;
    auto fixture = MakeFoundation(state, 1, 19, true);
    ASSERT_TRUE(fixture.foundation->Commands().EnableGpuTimestampsForDiagnostics());
    VulkanCommandRecording recording;
    ASSERT_EQ(fixture.foundation->Commands().Begin(recording, fixture.identity),
              VulkanCommandBeginStatus::SUCCESS);
    ASSERT_EQ(fixture.foundation->Commands().End(recording, fixture.identity),
              VulkanCommandEndStatus::SUCCESS);
    ASSERT_EQ(fixture.foundation->Commands().Submit(recording, fixture.identity,
        fixture.foundation->Completion()), VulkanCommandSubmitStatus::SUCCESS);
    ASSERT_EQ(fixture.foundation->Commands().Poll(recording, fixture.identity),
              VulkanCommandPollStatus::PENDING);
    EXPECT_EQ(state.queryReads, 0);
    state.waitIdleResult = idleResult;
    auto authority = fixture.foundation->Device().EstablishTerminalTeardownAuthority();
    ASSERT_TRUE(authority.authority);
    ASSERT_TRUE(fixture.foundation->ConsumeTerminalTeardownAuthority(*authority.authority));
    EXPECT_FALSE(fixture.foundation->Commands().IsQuiescent());
    EXPECT_EQ(state.queryReads, 0);
    EXPECT_EQ(state.events, (std::vector<std::string>{"query_pool", "command_pool"}));
    fixture.foundation.reset();
    EXPECT_EQ(state.events, (std::vector<std::string>{
        "query_pool", "command_pool", "semaphore", "device", "instance"}));
    EXPECT_FALSE(state.deviceAlive); g_state = nullptr;
  }
}
