#include "VulkanCommandPool.h"

#include "utils/log.h"
#include "utils/FlightRecorder.h"
#include "utils/FlightOwnerCausality.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <limits>
#include <type_traits>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace
{
template<typename Handle>
uint64_t HandleValue(Handle handle) noexcept
{
  if constexpr (std::is_pointer_v<Handle>)
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  else
    return static_cast<uint64_t>(handle);
}

// Record the accepted completion token, not a reserved marker or queue-submit attempt.
void TraceAcceptedCommand(const VulkanCompletionToken& token,
                          const VulkanCommandRecordingIdentity& instance,
                          const VulkanCommandOrigin& origin,
                          KODI::UTILS::FlightVulkanCommandStage stage,
                          KODI::UTILS::FlightEvent event) noexcept
{
  if (KODI::UTILS::CAUSAL::Enabled() && token.IsValid())
    KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::COMMAND_COMPLETION, event,
        static_cast<uint16_t>(stage),
        {KODI::UTILS::CurrentFlightApplicationIteration(), instance.value,
         token.executionContext.physicalDevice.value, token.executionContext.contextGeneration,
         token.queue.family, token.queue.index, HandleValue(token.semaphore),
         token.timelineValue, token.presentationGeneration,
         origin.ownerIdentity, origin.runtimeGeneration, origin.runtimeLocalDependenciesQualified});
}

std::optional<VulkanCommandRecordingIdentity> NextRecordingIdentity() noexcept
{
  static std::atomic<uint64_t> next{1};
  uint64_t value = next.load(std::memory_order_relaxed);
  while (value != 0 && value != std::numeric_limits<uint64_t>::max())
  {
    if (next.compare_exchange_weak(value, value + 1, std::memory_order_relaxed))
      return VulkanCommandRecordingIdentity{value};
  }
  return std::nullopt;
}

bool SameToken(const VulkanCompletionToken& left, const VulkanCompletionToken& right) noexcept
{
  return left.executionContext == right.executionContext && left.queue == right.queue &&
         left.semaphore == right.semaphore && left.timelineValue == right.timelineValue &&
         left.presentationGeneration == right.presentationGeneration;
}

bool QueueSubmitFailureProvesNotSubmitted(VkResult result) noexcept
{
  return result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY;
}

bool IsTerminalCompletionFailure(VulkanCompletionPollStatus status) noexcept
{
  return status == VulkanCompletionPollStatus::DEVICE_LOST ||
         status == VulkanCompletionPollStatus::INVALID_TOKEN ||
         status == VulkanCompletionPollStatus::WRONG_EXECUTION_DOMAIN;
}

void TraceSubmission(VkResult result, uint64_t sequence, VkQueue queue,
                     const VulkanCommandRecording& recording,
                     VulkanQueueCoordinate coordinate, uint64_t completionValue,
                     uint64_t waitCount, uint64_t signalCount) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
      result == VK_SUCCESS ? KODI::UTILS::FlightEvent::SUBMIT
                           : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(result),
      static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::HEADER),
      {sequence, HandleValue(queue), coordinate.family,
       coordinate.index, recording.instance.value, recording.origin.ownerIdentity,
       recording.origin.runtimeGeneration, recording.executionContext.contextGeneration,
       static_cast<uint64_t>(recording.slot), waitCount, signalCount, completionValue});
}

void TraceCommandStage(VkResult result, uint64_t sequence, VkQueue queue,
                      const VulkanCommandRecording& recording,
                      KODI::UTILS::FlightVulkanCommandStage stage,
                      VulkanQueueCoordinate coordinate, uint64_t completionValue,
                      uint64_t markerSequence) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
      result == VK_SUCCESS ? KODI::UTILS::FlightEvent::SUBMIT
                           : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(result),
      static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::COMMAND_STAGE_ASSOCIATION),
      {recording.instance.value, static_cast<uint64_t>(stage),
       recording.origin.ownerIdentity, recording.origin.runtimeGeneration,
       recording.executionContext.contextGeneration, sequence,
       static_cast<uint64_t>(recording.slot), coordinate.family, coordinate.index,
       HandleValue(queue), completionValue, markerSequence});
}

void TraceDependency(KODI::UTILS::FlightVulkanSubmitReason reason, VkResult result,
                     uint64_t sequence, VkQueue queue,
                     const VulkanCommandRecording& recording,
                     VulkanQueueCoordinate coordinate, uint64_t completionValue,
                     uint32_t index, VkSemaphore semaphore, uint64_t value,
                     uint64_t stageMask) noexcept
{
  if (!KODI::UTILS::FlightRecorderIsEnabled())
    return;
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
      result == VK_SUCCESS ? KODI::UTILS::FlightEvent::SUBMIT
                           : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(result), static_cast<uint16_t>(reason),
      {sequence, HandleValue(queue),
       recording.instance.value, completionValue, index,
       HandleValue(semaphore), value, stageMask,
       coordinate.family, coordinate.index, recording.executionContext.contextGeneration, 0});
}
} // namespace

VulkanCommandPool::VulkanCommandPool(VkDevice device,
                                     VulkanQueueAuthority& queueAuthority,
                                     GraphicsExecutionContextIdentity identity,
                                     VulkanQueueCoordinate queue,
                                     std::size_t capacity,
                                     VulkanCommandNativeApi api)
  : m_device(device),
    m_queueAuthority(&queueAuthority),
    m_identity(identity),
    m_queue(queue),
    m_api(api),
    m_slots(capacity)
{
  m_pendingCompletionSlots.reserve(capacity);
}

VulkanCommandPool::~VulkanCommandPool()
{
  Reset();
}

VulkanCommandPool::VulkanCommandPool(VulkanCommandPool&& other) noexcept
  : m_device(std::exchange(other.m_device, VK_NULL_HANDLE)),
    m_queueAuthority(std::exchange(other.m_queueAuthority, nullptr)),
    m_completionAuthority(std::exchange(other.m_completionAuthority, nullptr)),
    m_identity(other.m_identity),
    m_queue(other.m_queue),
    m_api(other.m_api),
    m_pool(std::exchange(other.m_pool, VK_NULL_HANDLE)),
    m_timestampQueryPool(std::exchange(other.m_timestampQueryPool, VK_NULL_HANDLE)),
    m_timestampValidBits(other.m_timestampValidBits),
    m_timestampPeriod(other.m_timestampPeriod),
    m_gpuTimestampCapture(std::exchange(other.m_gpuTimestampCapture, false)),
    m_slots(std::move(other.m_slots)),
    m_pendingCompletionSlots(std::move(other.m_pendingCompletionSlots)),
    m_abandonedForDeviceTeardown(std::exchange(other.m_abandonedForDeviceTeardown, false)),
    m_lastSubmitAttempted(std::exchange(other.m_lastSubmitAttempted, false)),
    m_lastSubmitResult(std::exchange(other.m_lastSubmitResult, VK_SUCCESS))
{
  other.m_identity = {};
  other.m_queue = {};
}

VulkanCommandPool& VulkanCommandPool::operator=(VulkanCommandPool&& other) noexcept
{
  if (this != &other)
  {
    if ((m_pool != VK_NULL_HANDLE || m_abandonedForDeviceTeardown) && !IsQuiescent())
    {
      CLog::Log(LOGERROR,
                "VulkanCommandPool: refusing move assignment over a non-quiescent live pool");
      return *this;
    }
    Reset();
    m_device = std::exchange(other.m_device, VK_NULL_HANDLE);
    m_queueAuthority = std::exchange(other.m_queueAuthority, nullptr);
    m_completionAuthority = std::exchange(other.m_completionAuthority, nullptr);
    m_identity = other.m_identity;
    m_queue = other.m_queue;
    m_api = other.m_api;
    m_pool = std::exchange(other.m_pool, VK_NULL_HANDLE);
    m_timestampQueryPool = std::exchange(other.m_timestampQueryPool, VK_NULL_HANDLE);
    m_timestampValidBits = other.m_timestampValidBits;
    m_timestampPeriod = other.m_timestampPeriod;
    m_gpuTimestampCapture = std::exchange(other.m_gpuTimestampCapture, false);
    m_slots = std::move(other.m_slots);
    m_pendingCompletionSlots = std::move(other.m_pendingCompletionSlots);
    m_abandonedForDeviceTeardown =
        std::exchange(other.m_abandonedForDeviceTeardown, false);
    m_lastSubmitAttempted = std::exchange(other.m_lastSubmitAttempted, false);
    m_lastSubmitResult = std::exchange(other.m_lastSubmitResult, VK_SUCCESS);
    other.m_identity = {};
    other.m_queue = {};
  }
  return *this;
}

VulkanCommandPoolCreateStatus VulkanCommandPool::Initialize() noexcept
{
  if (m_device == VK_NULL_HANDLE || m_queueAuthority == nullptr || !m_identity.IsValid() ||
      m_identity.backendType != GraphicsBackendType::VULKAN ||
      m_identity != m_queueAuthority->ExecutionContext())
    return VulkanCommandPoolCreateStatus::INVALID_EXECUTION_DOMAIN;
  if (!m_queueAuthority->Contains(m_queue))
    return VulkanCommandPoolCreateStatus::GRAPHICS_QUEUE_NOT_REGISTERED;
  if (m_slots.empty() || m_api.createCommandPool == nullptr ||
      m_api.destroyCommandPool == nullptr || m_api.allocateCommandBuffers == nullptr ||
      m_api.resetCommandBuffer == nullptr || m_api.beginCommandBuffer == nullptr ||
      m_api.endCommandBuffer == nullptr || m_api.queueSubmit == nullptr)
    return m_slots.empty() ? VulkanCommandPoolCreateStatus::INVALID_CAPACITY
                           : VulkanCommandPoolCreateStatus::CREATE_POOL_FAILED;

  VkCommandPoolCreateInfo poolInfo{};
  poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  poolInfo.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  poolInfo.queueFamilyIndex = m_queue.family;
  if (m_api.createCommandPool(m_device, &poolInfo, nullptr, &m_pool) != VK_SUCCESS)
    return VulkanCommandPoolCreateStatus::CREATE_POOL_FAILED;

  VkCommandBufferAllocateInfo allocateInfo{};
  allocateInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  allocateInfo.commandPool = m_pool;
  allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  allocateInfo.commandBufferCount = static_cast<uint32_t>(m_slots.size());
  std::vector<VkCommandBuffer> buffers(m_slots.size());
  if (m_api.allocateCommandBuffers(m_device, &allocateInfo, buffers.data()) != VK_SUCCESS)
  {
    m_api.destroyCommandPool(m_device, m_pool, nullptr);
    m_pool = VK_NULL_HANDLE;
    return VulkanCommandPoolCreateStatus::ALLOCATE_BUFFERS_FAILED;
  }
  for (std::size_t i = 0; i < m_slots.size(); ++i)
    m_slots[i].commandBuffer = buffers[i];
  m_timestampValidBits = m_queueAuthority->TimestampValidBits(m_queue);
  m_timestampPeriod = m_queueAuthority->TimestampPeriod();
  if (KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::FULL))
    static_cast<void>(EnableGpuTimestampsForDiagnostics());
  if (KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::FULL))
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
        KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::GPU_TIMESTAMP_CAPABILITY),
        {m_identity.contextGeneration, m_queue.family, m_queue.index, m_timestampValidBits,
         std::bit_cast<uint32_t>(m_timestampPeriod),
         static_cast<uint64_t>(m_timestampQueryPool != VK_NULL_HANDLE), m_slots.size()});
  return VulkanCommandPoolCreateStatus::SUCCESS;
}

bool VulkanCommandPool::EnableGpuTimestampsForDiagnostics() noexcept
{
  if (m_pool == VK_NULL_HANDLE || !IsQuiescent())
    return false;
  if (m_gpuTimestampCapture)
    return true;
  if (m_timestampValidBits == 0 || m_timestampValidBits > 64 ||
      !std::isfinite(m_timestampPeriod) || m_timestampPeriod <= 0.0F ||
      m_slots.size() > UINT32_MAX / 2 || !m_api.createQueryPool ||
      !m_api.destroyQueryPool || !m_api.cmdResetQueryPool ||
      !m_api.cmdWriteTimestamp || !m_api.getQueryPoolResults)
    return false;
  VkQueryPoolCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
  info.queryType = VK_QUERY_TYPE_TIMESTAMP;
  info.queryCount = static_cast<uint32_t>(m_slots.size() * 2);
  VkQueryPool queries{VK_NULL_HANDLE};
  if (m_api.createQueryPool(m_device, &info, nullptr, &queries) != VK_SUCCESS ||
      queries == VK_NULL_HANDLE)
    return false;
  m_timestampQueryPool = queries;
  m_gpuTimestampCapture = true;
  return true;
}

VulkanCommandBeginStatus VulkanCommandPool::Begin(
    VulkanCommandRecording& recording, const GraphicsExecutionContextIdentity& identity) noexcept
{
  return Begin(recording, identity, {}, KODI::UTILS::FlightVulkanCommandStage::UNCLASSIFIED);
}

VulkanCommandBeginStatus VulkanCommandPool::Begin(
    VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    const VulkanCommandOrigin& origin) noexcept
{
  return Begin(recording, identity, origin, KODI::UTILS::FlightVulkanCommandStage::UNCLASSIFIED);
}

VulkanCommandBeginStatus VulkanCommandPool::Begin(
    VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    const VulkanCommandOrigin& origin,
    KODI::UTILS::FlightVulkanCommandStage stage) noexcept
{
  recording = {};
  if (identity != m_identity || (origin.IsValid() && origin.executionContext != identity))
    return VulkanCommandBeginStatus::INVALID_EXECUTION_DOMAIN;
  if (m_pool == VK_NULL_HANDLE)
    return VulkanCommandBeginStatus::NOT_INITIALIZED;
  auto it = std::find_if(m_slots.begin(), m_slots.end(),
                         [](const Slot& slot) { return slot.state == VulkanCommandSlotState::FREE; });
  if (it == m_slots.end())
    return VulkanCommandBeginStatus::CAPACITY_EXHAUSTED;
  const auto slotIndex = static_cast<std::size_t>(std::distance(m_slots.begin(), it));
  if (m_api.resetCommandBuffer(it->commandBuffer, 0) != VK_SUCCESS)
    return VulkanCommandBeginStatus::RESET_FAILED;
  const auto instance = NextRecordingIdentity();
  if (!instance)
    return VulkanCommandBeginStatus::RECORDING_ID_EXHAUSTED;
  m_lastSubmitAttempted = false;
  m_lastSubmitResult = VK_SUCCESS;
  VkCommandBufferBeginInfo beginInfo{};
  beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  if (m_api.beginCommandBuffer(it->commandBuffer, &beginInfo) != VK_SUCCESS)
    return VulkanCommandBeginStatus::BEGIN_FAILED;
  if (m_gpuTimestampCapture)
  {
    const uint32_t firstQuery = static_cast<uint32_t>(slotIndex * 2);
    m_api.cmdResetQueryPool(it->commandBuffer, m_timestampQueryPool, firstQuery, 2);
    m_api.cmdWriteTimestamp(it->commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                        m_timestampQueryPool, firstQuery);
  }
  it->state = VulkanCommandSlotState::RECORDING;
  it->instance = *instance;
  it->origin = origin;
  it->stage = stage;
  it->failure = {};
  it->completion = {};
  it->completionPollAttempts = 0;
  it->completionPollPendingResults = 0;
  it->firstCompletionPollNs = 0;
  it->firstPendingCompletionPollNs = 0;
  it->lastPendingCompletionPollNs = 0;
  it->lastCompletionPollStartNs = 0;
  it->maximumCompletionPollIntervalNs = 0;
  recording = {slotIndex, it->commandBuffer, m_identity, *instance, origin, stage};
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_COMMAND,
      KODI::UTILS::FlightEvent::STATE, 1, origin.runtimeLocalDependenciesQualified ? 1 : 0,
      {instance->value, origin.ownerIdentity, origin.runtimeGeneration,
       identity.contextGeneration, slotIndex, m_queue.family, 0, 0});
  if (KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::FULL))
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_RESOURCE, KODI::UTILS::FlightEvent::STATE, 0,
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanResourceReason::COMMAND_RECORDING),
        {instance->value, HandleValue(it->commandBuffer), static_cast<uint64_t>(stage),
         origin.ownerIdentity, origin.runtimeGeneration, identity.contextGeneration, slotIndex,
         m_queue.family, m_queue.index,
         static_cast<uint64_t>(origin.runtimeLocalDependenciesQualified)});
  return VulkanCommandBeginStatus::SUCCESS;
}

VulkanCommandEndStatus VulkanCommandPool::End(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity) noexcept
{
  if (identity != m_identity)
    return VulkanCommandEndStatus::INVALID_RECORDING;
  auto* slot = Find(recording);
  if (slot == nullptr || slot->state != VulkanCommandSlotState::RECORDING)
    return VulkanCommandEndStatus::INVALID_RECORDING;
  if (m_gpuTimestampCapture)
  {
    const uint32_t firstQuery = static_cast<uint32_t>(recording.slot * 2);
    m_api.cmdWriteTimestamp(recording.commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                        m_timestampQueryPool, firstQuery + 1);
  }
  if (m_api.endCommandBuffer(slot->commandBuffer) != VK_SUCCESS)
    return VulkanCommandEndStatus::END_FAILED;
  slot->state = VulkanCommandSlotState::EXECUTABLE;
  return VulkanCommandEndStatus::SUCCESS;
}

VulkanCommandAbortStatus VulkanCommandPool::Abort(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity) noexcept
{
  if (identity != m_identity)
    return VulkanCommandAbortStatus::INVALID_EXECUTION_DOMAIN;
  auto* slot = Find(recording);
  if (slot == nullptr || slot->state != VulkanCommandSlotState::RECORDING)
    return VulkanCommandAbortStatus::INVALID_RECORDING;
  if (m_api.resetCommandBuffer == nullptr ||
      m_api.resetCommandBuffer(slot->commandBuffer, 0) != VK_SUCCESS)
    return VulkanCommandAbortStatus::RESET_FAILED;
  ReleaseSlot(*slot);
  return VulkanCommandAbortStatus::SUCCESS;
}

bool VulkanCommandPool::DiscardUnsubmitted(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity) noexcept
{
  if (identity != m_identity || m_api.resetCommandBuffer == nullptr)
    return false;
  auto* const slot = Find(recording);
  if (!slot)
    return false;
  const bool recordingOrExecutable = slot->state == VulkanCommandSlotState::RECORDING ||
                                     slot->state == VulkanCommandSlotState::EXECUTABLE;
  const bool provenUnsubmittedFailure =
      slot->state == VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE &&
      slot->failure.submission == VulkanCommandSubmissionDisposition::NOT_SUBMITTED &&
      (slot->failure.phase == VulkanCommandShutdownFailurePhase::COMMAND_SUBMISSION ||
       slot->failure.phase == VulkanCommandShutdownFailurePhase::MARKER_RESERVATION);
  if ((!recordingOrExecutable && !provenUnsubmittedFailure) ||
      m_api.resetCommandBuffer(slot->commandBuffer, 0) != VK_SUCCESS)
    return false;
  ReleaseSlot(*slot);
  return true;
}

VulkanCommandSubmitStatus VulkanCommandPool::Submit(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    VulkanCompletionAuthority& completion) noexcept
{
  VulkanCompletionToken ignored;
  return Submit(recording, identity, completion, ignored);
}

VulkanCommandSubmitStatus VulkanCommandPool::Submit(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    VulkanCompletionAuthority& completion,
    VulkanCompletionToken& token) noexcept
{
  VulkanGpuCompletionDependency ignored;
  return Submit(recording, identity, completion, token, ignored);
}

VulkanCommandSubmitStatus VulkanCommandPool::Submit(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    VulkanCompletionAuthority& completion,
    VulkanCompletionToken& token,
    VulkanGpuCompletionDependency& acceptedSubmission) noexcept
{
  token = {};
  acceptedSubmission = {};
  if (identity != m_identity || completion.ExecutionContext() != m_identity ||
      completion.QueueAuthority() != m_queueAuthority || completion.QueueCoordinate() != m_queue)
    return VulkanCommandSubmitStatus::INVALID_EXECUTION_DOMAIN;
  auto* slot = Find(recording);
  if (slot == nullptr || slot->state != VulkanCommandSlotState::EXECUTABLE)
    return VulkanCommandSubmitStatus::INVALID_COMMAND;
  const auto queue = m_queueAuthority ? m_queueAuthority->Queue(m_queue) : std::nullopt;
  auto lock = m_queueAuthority ? m_queueAuthority->Acquire(m_queue)
                               : std::optional<VulkanQueueLock>{};
  if (!queue || !lock || !lock->IsHeld())
    return VulkanCommandSubmitStatus::QUEUE_NOT_REGISTERED;

  VkSubmitInfo submitInfo{};
  submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submitInfo.commandBufferCount = 1;
  submitInfo.pCommandBuffers = &slot->commandBuffer;
  m_lastSubmitAttempted = true;
  const uint64_t submitSequence = KODI::UTILS::FlightRecorderIsEnabled()
                                      ? m_queueAuthority->NextSubmissionSequence(m_queue)
                                      : 0;
  const VkResult result = m_api.queueSubmit(*queue, 1, &submitInfo, VK_NULL_HANDLE);
  m_lastSubmitResult = result;
  TraceSubmission(result, submitSequence, *queue, recording, m_queue, 0, 0, 0);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_COMMAND,
      result == VK_SUCCESS ? KODI::UTILS::FlightEvent::SUBMIT
                           : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(result), 0,
      {recording.instance.value, slot->origin.ownerIdentity, slot->origin.runtimeGeneration,
       identity.contextGeneration, recording.slot, m_queue.family, 0, 0});
  if (result != VK_SUCCESS)
  {
    TraceCommandStage(result, submitSequence, *queue, recording, slot->stage, m_queue, 0, 0);
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    slot->failure = {VulkanCommandShutdownFailurePhase::COMMAND_SUBMISSION,
                     QueueSubmitFailureProvesNotSubmitted(result)
                         ? VulkanCommandSubmissionDisposition::NOT_SUBMITTED
                         : VulkanCommandSubmissionDisposition::UNKNOWN,
                     result};
    return result == VK_ERROR_DEVICE_LOST ? VulkanCommandSubmitStatus::DEVICE_LOST
                                          : VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED;
  }
  lock.reset();
  m_completionAuthority = &completion;

  uint64_t markerSequence{};
  const auto markerStatus = completion.IssueMarker(token, &markerSequence);
  TraceCommandStage(VK_SUCCESS, submitSequence, *queue, recording, slot->stage, m_queue,
                    token.timelineValue, markerSequence);
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
        markerStatus == VulkanCompletionIssueStatus::SUCCESS
            ? KODI::UTILS::FlightEvent::TRANSFER
            : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(markerStatus),
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::COMMAND_MARKER_BINDING),
        {submitSequence, markerSequence, recording.instance.value,
         HandleValue(token.semaphore), token.timelineValue, HandleValue(*queue),
         m_queue.family, m_queue.index, identity.contextGeneration,
         slot->origin.ownerIdentity, slot->origin.runtimeGeneration, 0});
  if (markerStatus != VulkanCompletionIssueStatus::SUCCESS)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    slot->failure = {VulkanCommandShutdownFailurePhase::POST_SUBMISSION_MARKER,
                     VulkanCommandSubmissionDisposition::SUBMITTED, VK_SUCCESS, markerStatus};
    return VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED;
  }
  slot->completion = token;
  slot->state = VulkanCommandSlotState::SUBMITTED_PENDING;
  const auto dependency = completion.AcceptedSubmissionDependency(token);
  if (!dependency)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    slot->failure = {VulkanCommandShutdownFailurePhase::POST_SUBMISSION_MARKER,
                     VulkanCommandSubmissionDisposition::SUBMITTED, VK_SUCCESS};
    return VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED;
  }
  m_pendingCompletionSlots.push_back(recording.slot);
  acceptedSubmission = *dependency;
  TraceAcceptedCommand(token, slot->instance, slot->origin, slot->stage,
                       KODI::UTILS::FlightEvent::SUBMIT);
  return VulkanCommandSubmitStatus::SUCCESS;
}

VulkanCommandSubmitStatus VulkanCommandPool::Submit(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    VulkanCompletionAuthority& completion,
    const VulkanCommandSubmitSynchronization& synchronization,
    VulkanCompletionToken& token) noexcept
{
  VulkanGpuCompletionDependency ignored;
  return Submit(recording, identity, completion, synchronization, token, ignored);
}

VulkanCommandSubmitStatus VulkanCommandPool::Submit(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    VulkanCompletionAuthority& completion,
    const VulkanCommandSubmitSynchronization& synchronization,
    VulkanCompletionToken& token,
    VulkanGpuCompletionDependency& acceptedSubmission) noexcept
{
  token = {};
  acceptedSubmission = {};
  if (identity != m_identity || completion.ExecutionContext() != m_identity ||
      completion.QueueAuthority() != m_queueAuthority || completion.QueueCoordinate() != m_queue)
    return VulkanCommandSubmitStatus::INVALID_EXECUTION_DOMAIN;
  if (!synchronization.IsValid())
    return VulkanCommandSubmitStatus::INVALID_COMMAND;
  auto* slot = Find(recording);
  if (slot == nullptr || slot->state != VulkanCommandSlotState::EXECUTABLE)
    return VulkanCommandSubmitStatus::INVALID_COMMAND;
  const auto queue = m_queueAuthority ? m_queueAuthority->Queue(m_queue) : std::nullopt;
  auto lock = m_queueAuthority ? m_queueAuthority->Acquire(m_queue)
                               : std::optional<VulkanQueueLock>{};
  if (!queue || !lock || !lock->IsHeld())
    return VulkanCommandSubmitStatus::QUEUE_NOT_REGISTERED;

  for (uint32_t i = 0; i < synchronization.waitCount; ++i)
  {
    if (!synchronization.waits[i].IsValid())
      return VulkanCommandSubmitStatus::INVALID_COMMAND;
  }
  for (uint32_t i = 0; i < synchronization.signalCount; ++i)
  {
    if (!synchronization.signals[i].IsValid())
      return VulkanCommandSubmitStatus::INVALID_COMMAND;
  }
  for (uint32_t i = 0; i < synchronization.timelineWaitCount; ++i)
  {
    const auto& wait = synchronization.timelineWaits[i];
    if (!wait.IsValid() || wait.dependency->Token().executionContext != identity ||
        wait.dependency->Token().queue != m_queue ||
        wait.dependency->Token().semaphore != completion.Semaphore() ||
        wait.dependency->Token().timelineValue > completion.LastAllocatedValue())
      return VulkanCommandSubmitStatus::INVALID_COMMAND;
  }

  VulkanCompletionToken reservedToken;
  const auto reserveStatus = completion.ReserveMarker(reservedToken);
  if (reserveStatus != VulkanCompletionIssueStatus::SUCCESS)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    slot->failure = {
        VulkanCommandShutdownFailurePhase::MARKER_RESERVATION,
        VulkanCommandSubmissionDisposition::NOT_SUBMITTED,
        VK_SUCCESS, reserveStatus};
    return VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED;
  }
  std::vector<VkSemaphore> waitSemaphores;
  std::vector<VkPipelineStageFlags> waitStages;
  waitSemaphores.reserve(synchronization.waitCount + synchronization.timelineWaitCount);
  waitStages.reserve(synchronization.waitCount + synchronization.timelineWaitCount);
  std::vector<uint64_t> waitSemaphoreValues;
  waitSemaphoreValues.reserve(synchronization.waitCount + synchronization.timelineWaitCount);
  for (uint32_t i = 0; i < synchronization.waitCount; ++i)
  {
    waitSemaphores.push_back(synchronization.waits[i].semaphore);
    waitStages.push_back(synchronization.waits[i].stageMask);
    waitSemaphoreValues.push_back(0);
  }
  for (uint32_t i = 0; i < synchronization.timelineWaitCount; ++i)
  {
    const auto& wait = synchronization.timelineWaits[i];
    waitSemaphores.push_back(wait.dependency->Token().semaphore);
    waitStages.push_back(wait.stageMask);
    waitSemaphoreValues.push_back(wait.dependency->Token().timelineValue);
  }
  std::vector<VkSemaphore> signalSemaphores;
  std::vector<uint64_t> signalSemaphoreValues;
  signalSemaphores.reserve(synchronization.signalCount + 1);
  signalSemaphoreValues.reserve(synchronization.signalCount + 1);
  for (uint32_t i = 0; i < synchronization.signalCount; ++i)
  {
    signalSemaphores.push_back(synchronization.signals[i].semaphore);
    signalSemaphoreValues.push_back(0);
  }
  signalSemaphores.push_back(completion.Semaphore());
  signalSemaphoreValues.push_back(reservedToken.timelineValue);
  VkTimelineSemaphoreSubmitInfo timelineInfo{};
  timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
  timelineInfo.waitSemaphoreValueCount = waitSemaphoreValues.size();
  timelineInfo.pWaitSemaphoreValues = waitSemaphoreValues.data();
  timelineInfo.signalSemaphoreValueCount = signalSemaphoreValues.size();
  timelineInfo.pSignalSemaphoreValues = signalSemaphoreValues.data();
  VkSubmitInfo submitInfo{};
  submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submitInfo.pNext = &timelineInfo;
  submitInfo.waitSemaphoreCount = waitSemaphores.size();
  submitInfo.pWaitSemaphores = waitSemaphores.data();
  submitInfo.pWaitDstStageMask = waitStages.data();
  submitInfo.commandBufferCount = 1;
  submitInfo.pCommandBuffers = &slot->commandBuffer;
  submitInfo.signalSemaphoreCount = signalSemaphores.size();
  submitInfo.pSignalSemaphores = signalSemaphores.data();
  m_lastSubmitAttempted = true;
  const uint64_t submitSequence = KODI::UTILS::FlightRecorderIsEnabled()
                                      ? m_queueAuthority->NextSubmissionSequence(m_queue)
                                      : 0;
  const VkResult result = m_api.queueSubmit(*queue, 1, &submitInfo, VK_NULL_HANDLE);
  m_lastSubmitResult = result;
  TraceSubmission(result, submitSequence, *queue, recording, m_queue,
                  reservedToken.timelineValue, waitSemaphores.size(), signalSemaphores.size());
  for (uint32_t i = 0; i < synchronization.waitCount; ++i)
    TraceDependency(KODI::UTILS::FlightVulkanSubmitReason::WAIT_BINARY, result,
                    submitSequence, *queue, recording, m_queue,
                    reservedToken.timelineValue, i, synchronization.waits[i].semaphore, 0,
                    synchronization.waits[i].stageMask);
  for (uint32_t i = 0; i < synchronization.timelineWaitCount; ++i)
  {
    const auto& wait = synchronization.timelineWaits[i];
    const auto& token = wait.dependency->Token();
    TraceDependency(KODI::UTILS::FlightVulkanSubmitReason::WAIT_TIMELINE, result,
                    submitSequence, *queue, recording, m_queue,
                    reservedToken.timelineValue, synchronization.waitCount + i,
                    token.semaphore, token.timelineValue, wait.stageMask);
  }
  for (uint32_t i = 0; i < synchronization.signalCount; ++i)
    TraceDependency(KODI::UTILS::FlightVulkanSubmitReason::SIGNAL_BINARY, result,
                    submitSequence, *queue, recording, m_queue,
                    reservedToken.timelineValue, i, synchronization.signals[i].semaphore, 0, 0);
  TraceDependency(KODI::UTILS::FlightVulkanSubmitReason::SIGNAL_TIMELINE, result,
                  submitSequence, *queue, recording, m_queue,
                  reservedToken.timelineValue, synchronization.signalCount,
                  completion.Semaphore(), reservedToken.timelineValue, 0);
  TraceCommandStage(result, submitSequence, *queue, recording, slot->stage, m_queue,
                    reservedToken.timelineValue, 0);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VULKAN_COMMAND,
      result == VK_SUCCESS ? KODI::UTILS::FlightEvent::SUBMIT
                           : KODI::UTILS::FlightEvent::REJECT,
      static_cast<uint16_t>(result), 1,
      {recording.instance.value, slot->origin.ownerIdentity, slot->origin.runtimeGeneration,
       identity.contextGeneration, recording.slot, m_queue.family, 0, 0});
  if (result != VK_SUCCESS)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    slot->failure = {VulkanCommandShutdownFailurePhase::COMMAND_SUBMISSION,
                     QueueSubmitFailureProvesNotSubmitted(result)
                         ? VulkanCommandSubmissionDisposition::NOT_SUBMITTED
                         : VulkanCommandSubmissionDisposition::UNKNOWN,
                     result};
    return result == VK_ERROR_DEVICE_LOST ? VulkanCommandSubmitStatus::DEVICE_LOST
                                          : VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED;
  }
  lock.reset();
  m_completionAuthority = &completion;

  token = reservedToken;
  slot->completion = token;
  slot->state = VulkanCommandSlotState::SUBMITTED_PENDING;
  const auto dependency = completion.AcceptedSubmissionDependency(token);
  if (!dependency)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    slot->failure = {VulkanCommandShutdownFailurePhase::POST_SUBMISSION_MARKER,
                     VulkanCommandSubmissionDisposition::SUBMITTED, VK_SUCCESS};
    return VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED;
  }
  m_pendingCompletionSlots.push_back(recording.slot);
  acceptedSubmission = *dependency;
  TraceAcceptedCommand(token, slot->instance, slot->origin, slot->stage,
                       KODI::UTILS::FlightEvent::SUBMIT);
  return VulkanCommandSubmitStatus::SUCCESS;
}

VulkanCommandSubmitStatus VulkanCommandPool::SubmitTransferContinuation(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    VulkanCompletionAuthority& completion,
    const VulkanGpuCompletionDependency& producer,
    const VulkanCommandSubmitSynchronization& binarySynchronization,
    VulkanAcceptedTransferContinuation& accepted) noexcept
{
  accepted = {};
  if (!producer.IsValid() || !binarySynchronization.IsValid() ||
      binarySynchronization.timelineWaitCount != 0)
    return VulkanCommandSubmitStatus::INVALID_COMMAND;
  const VulkanTimelineSemaphoreWait wait{&producer, VK_PIPELINE_STAGE_TRANSFER_BIT};
  auto sync = binarySynchronization;
  sync.timelineWaits = &wait;
  sync.timelineWaitCount = 1;
  VulkanCompletionToken token;
  VulkanGpuCompletionDependency consumer;
  const auto result = Submit(recording, identity, completion, sync, token, consumer);
  if (result == VulkanCommandSubmitStatus::SUCCESS)
    accepted = VulkanAcceptedTransferContinuation{producer, consumer, recording};
  return result;
}

VulkanCommandPollStatus VulkanCommandPool::Poll(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity) noexcept
{
  if (identity != m_identity)
    return VulkanCommandPollStatus::WRONG_EXECUTION_DOMAIN;
  auto* slot = Find(recording);
  if (slot == nullptr)
    return VulkanCommandPollStatus::INVALID_COMMAND;
  if (slot->state == VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE)
    return VulkanCommandPollStatus::COMPLETION_EVIDENCE_UNAVAILABLE;
  if (slot->state != VulkanCommandSlotState::SUBMITTED_PENDING)
    return VulkanCommandPollStatus::INVALID_COMMAND;
  if (m_completionAuthority == nullptr)
    return VulkanCommandPollStatus::COMPLETION_EVIDENCE_UNAVAILABLE;
  const bool pollAccountingEnabled = KODI::UTILS::FlightRecorderIsEnabled();
  const uint64_t pollStartNs = pollAccountingEnabled
                                   ? KODI::UTILS::FlightRecorderMonotonicNowNs()
                                   : 0;
  if (pollAccountingEnabled)
  {
    if (slot->completionPollAttempts != 0 &&
        pollStartNs >= slot->lastCompletionPollStartNs)
      slot->maximumCompletionPollIntervalNs =
          std::max(slot->maximumCompletionPollIntervalNs,
                   pollStartNs - slot->lastCompletionPollStartNs);
    if (slot->completionPollAttempts == 0)
      slot->firstCompletionPollNs = pollStartNs;
    ++slot->completionPollAttempts;
    slot->lastCompletionPollStartNs = pollStartNs;
  }
  const auto completion = m_completionAuthority->Poll(slot->completion);
  const auto recordPoll = [&](KODI::UTILS::FlightVulkanSubmitReason reason)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
        completion == VulkanCompletionPollStatus::COMPLETE ? KODI::UTILS::FlightEvent::COMPLETE
                                                            : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(completion), static_cast<uint16_t>(reason),
        {slot->instance.value, slot->completion.timelineValue,
         slot->completion.presentationGeneration, slot->origin.ownerIdentity,
         slot->origin.runtimeGeneration, slot->origin.executionContext.contextGeneration,
         recording.slot, m_queue.family, m_queue.index});
  };
  if (!slot->firstCompletionPollRecorded)
  {
    recordPoll(KODI::UTILS::FlightVulkanSubmitReason::COMPLETION_FIRST_POLL);
    slot->firstCompletionPollRecorded = true;
  }
  if (completion == VulkanCompletionPollStatus::PENDING)
  {
    if (pollAccountingEnabled)
    {
      ++slot->completionPollPendingResults;
      if (slot->firstPendingCompletionPollNs == 0)
        slot->firstPendingCompletionPollNs = pollStartNs;
      slot->lastPendingCompletionPollNs = pollStartNs;
    }
    if (!slot->firstPendingCompletionRecorded)
    {
      recordPoll(KODI::UTILS::FlightVulkanSubmitReason::COMPLETION_FIRST_PENDING);
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_COMMAND, KODI::UTILS::FlightEvent::DEFER,
          static_cast<uint16_t>(completion), 2,
          {slot->instance.value, slot->origin.ownerIdentity, slot->origin.runtimeGeneration,
           slot->completion.timelineValue, slot->completion.presentationGeneration,
           slot->origin.executionContext.contextGeneration, recording.slot, m_queue.family});
      slot->firstPendingCompletionRecorded = true;
    }
  }
  else if (completion == VulkanCompletionPollStatus::COMPLETE && pollAccountingEnabled)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
        KODI::UTILS::FlightEvent::COMPLETE, static_cast<uint16_t>(completion),
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::COMPLETION_POLL_SUMMARY),
        {slot->instance.value, slot->completion.timelineValue,
         slot->completion.presentationGeneration, recording.slot,
         slot->completion.executionContext.contextGeneration,
         slot->completionPollAttempts, slot->completionPollPendingResults,
         slot->firstCompletionPollNs, slot->firstPendingCompletionPollNs,
         slot->lastPendingCompletionPollNs, slot->maximumCompletionPollIntervalNs,
         (static_cast<uint64_t>(m_queue.family) << 32) | m_queue.index});
  }
  return ApplyCompletion(*slot, completion, VulkanCommandShutdownFailurePhase::COMPLETION_POLL);
}

VulkanCommandPollStatus VulkanCommandPool::Wait(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    uint64_t timeoutNanoseconds) noexcept
{
  if (identity != m_identity)
    return VulkanCommandPollStatus::WRONG_EXECUTION_DOMAIN;
  auto* slot = Find(recording);
  if (slot == nullptr)
    return VulkanCommandPollStatus::INVALID_COMMAND;
  if (slot->state == VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE)
    return VulkanCommandPollStatus::COMPLETION_EVIDENCE_UNAVAILABLE;
  if (slot->state != VulkanCommandSlotState::SUBMITTED_PENDING)
    return VulkanCommandPollStatus::INVALID_COMMAND;
  if (m_completionAuthority == nullptr)
    return VulkanCommandPollStatus::COMPLETION_EVIDENCE_UNAVAILABLE;
  return ApplyCompletion(*slot,
                         m_completionAuthority->Wait(slot->completion, timeoutNanoseconds),
                         VulkanCommandShutdownFailurePhase::COMPLETION_WAIT);
}

VulkanCommandShutdownObservation VulkanCommandPool::ObserveShutdown() const
{
  VulkanCommandShutdownObservation observation;
  bool hasProgressable{};
  for (std::size_t index = 0; index < m_slots.size(); ++index)
  {
    const auto& slot = m_slots[index];
    if (slot.state == VulkanCommandSlotState::FREE)
      continue;

    VulkanCommandShutdownObligation obligation;
    obligation.slot = index;
    obligation.instance = slot.instance;
    obligation.origin = slot.origin;
    obligation.state = slot.state;
    obligation.action = ShutdownAction(slot);
    obligation.completion = slot.completion;
    obligation.failure = slot.failure;
    if (obligation.action == VulkanCommandShutdownAction::TERMINAL_FAILURE)
      observation.status = VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE;
    else
      hasProgressable = true;
    observation.obligations.emplace_back(std::move(obligation));
  }

  if (observation.status != VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE &&
      hasProgressable)
    observation.status = VulkanCommandShutdownObservationStatus::PROGRESSABLE;
  return observation;
}

VulkanRuntimeCommandObservation VulkanCommandPool::ObserveRuntime(
    const VulkanCommandOrigin& origin) const noexcept
{
  VulkanRuntimeCommandObservation observation;
  if (!origin.IsValid() || origin.executionContext != m_identity)
  {
    observation.unknownOutstanding = 1;
    return observation;
  }
  for (const auto& slot : m_slots)
  {
    if (slot.state == VulkanCommandSlotState::FREE)
      continue;
    if (!slot.origin.IsValid())
      ++observation.unknownOutstanding;
    else if (slot.origin.ownerIdentity == origin.ownerIdentity &&
             slot.origin.executionContext == origin.executionContext)
    {
      if (!slot.origin.runtimeLocalDependenciesQualified)
        ++observation.unknownOutstanding;
      else if (slot.origin.runtimeGeneration == origin.runtimeGeneration)
        ++observation.runtimeOutstanding;
      else
        ++observation.sameOwnerOtherGenerationOutstanding;
    }
    else if (!slot.origin.runtimeLocalDependenciesQualified)
      ++observation.unknownOutstanding;
    else
      ++observation.otherRuntimeOutstanding;
  }
  return observation;
}

std::optional<VulkanGpuCompletionDependency> VulkanCommandPool::ObservePendingRuntimeCompletion(
    const VulkanCommandOrigin& origin) const noexcept
{
  if (!origin.IsValid() || !origin.runtimeLocalDependenciesQualified ||
      origin.executionContext != m_identity || !m_completionAuthority)
    return std::nullopt;

  const Slot* earliest = nullptr;
  for (const auto index : m_pendingCompletionSlots)
  {
    const auto& slot = m_slots[index];
    // SUBMITTED_PENDING is established only after accepted submission and marker issue.
    // Unknown, foreign and evidence-unavailable commands retain their own obligations.
    if (slot.state != VulkanCommandSlotState::SUBMITTED_PENDING || slot.origin != origin ||
        !slot.completion.IsValid())
      continue;
    if (!earliest || slot.completion.timelineValue < earliest->completion.timelineValue)
      earliest = &slot;
  }
  return earliest ? m_completionAuthority->AcceptedSubmissionDependency(earliest->completion)
                  : std::nullopt;
}

std::optional<VulkanGpuCompletionDependency> VulkanCommandPool::ObserveNextRuntimeWakeAfter(
    const VulkanCommandOrigin& origin, const VulkanCompletionToken& observedHead) const noexcept
{
  const auto head = ObservePendingRuntimeCompletion(origin);
  if (!head || head->Token() != observedHead)
    return std::nullopt;

  uint64_t counter{};
  if (m_completionAuthority->Poll(observedHead, counter) != VulkanCompletionPollStatus::COMPLETE)
    return std::nullopt;

  const Slot* earliest = nullptr;
  for (const auto index : m_pendingCompletionSlots)
  {
    const auto& slot = m_slots[index];
    if (slot.state != VulkanCommandSlotState::SUBMITTED_PENDING || slot.origin != origin ||
        !slot.completion.IsValid() || slot.completion.timelineValue <= counter)
      continue;
    if (!earliest || slot.completion.timelineValue < earliest->completion.timelineValue)
      earliest = &slot;
  }
  return earliest ? m_completionAuthority->AcceptedSubmissionDependency(earliest->completion)
                  : std::nullopt;
}

std::optional<VulkanGpuCompletionDependency> VulkanCommandPool::ObservePendingCompositionContinuation(
    const VulkanCommandOrigin& origin,
    const VulkanCompletionToken& producer,
    const VulkanCompletionToken& consumer,
    KODI::UTILS::FlightVulkanCommandStage outputStage) const noexcept
{
  using Stage = KODI::UTILS::FlightVulkanCommandStage;
  if ((outputStage != Stage::SDR_OUTPUT && outputStage != Stage::PQ_OUTPUT) ||
      !origin.IsValid() || !origin.runtimeLocalDependenciesQualified || !m_completionAuthority ||
      origin.executionContext != m_identity || !producer.IsValid() || !consumer.IsValid() ||
      producer.executionContext != m_identity || consumer.executionContext != m_identity ||
      producer.queue != m_queue || consumer.queue != m_queue ||
      producer.semaphore != m_completionAuthority->Semaphore() ||
      consumer.semaphore != producer.semaphore || producer.presentationGeneration != 0 ||
      consumer.presentationGeneration != 0 || producer.timelineValue >= consumer.timelineValue)
    return std::nullopt;

  bool producerAccepted = false;
  bool consumerAccepted = false;
  for (const auto index : m_pendingCompletionSlots)
  {
    const auto& slot = m_slots[index];
    if (slot.state != VulkanCommandSlotState::SUBMITTED_PENDING || !slot.completion.IsValid())
      return std::nullopt;
    if (slot.completion == producer && slot.origin == origin &&
        slot.stage == KODI::UTILS::FlightVulkanCommandStage::COMPOSITION)
      producerAccepted = true;
    else if (slot.completion == consumer && slot.origin == origin &&
             slot.stage == outputStage)
      consumerAccepted = true;
    else if (slot.completion.timelineValue <= consumer.timelineValue)
      return std::nullopt;
  }
  if (!producerAccepted || !consumerAccepted)
    return std::nullopt;
  return m_completionAuthority->AcceptedSubmissionDependency(consumer);
}

VulkanCommandShutdownResolveStatus VulkanCommandPool::ResolveShutdownObligation(
    const VulkanCommandShutdownObligation& obligation, uint64_t timeoutNanoseconds) noexcept
{
  if (obligation.slot >= m_slots.size() || !obligation.instance.IsValid())
    return VulkanCommandShutdownResolveStatus::INVALID_OBLIGATION;
  auto& slot = m_slots[obligation.slot];
  if (slot.instance != obligation.instance || slot.state != obligation.state)
    return VulkanCommandShutdownResolveStatus::STALE_OBLIGATION;
  if (!MatchesObligation(slot, obligation))
    return VulkanCommandShutdownResolveStatus::STALE_OBLIGATION;
  if (obligation.action == VulkanCommandShutdownAction::TERMINAL_FAILURE)
    return VulkanCommandShutdownResolveStatus::TERMINAL_FAILURE;

  if (obligation.action == VulkanCommandShutdownAction::CANCEL_RECORDING ||
      obligation.action == VulkanCommandShutdownAction::DISCARD_EXECUTABLE ||
      obligation.action == VulkanCommandShutdownAction::DISCARD_UNSUBMITTED_FAILURE)
  {
    if (m_api.resetCommandBuffer == nullptr ||
        m_api.resetCommandBuffer(slot.commandBuffer, 0) != VK_SUCCESS)
      return VulkanCommandShutdownResolveStatus::RESET_FAILED;
    ReleaseSlot(slot);
    return VulkanCommandShutdownResolveStatus::RESOLVED;
  }

  if (obligation.action != VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION ||
      !m_completionAuthority || !obligation.completion.IsValid())
    return VulkanCommandShutdownResolveStatus::TERMINAL_FAILURE;

  const auto status = ApplyCompletion(
      slot, m_completionAuthority->Wait(obligation.completion, timeoutNanoseconds),
      VulkanCommandShutdownFailurePhase::COMPLETION_WAIT);
  switch (status)
  {
    case VulkanCommandPollStatus::COMPLETE: return VulkanCommandShutdownResolveStatus::RESOLVED;
    case VulkanCommandPollStatus::PENDING: return VulkanCommandShutdownResolveStatus::PENDING;
    case VulkanCommandPollStatus::DEVICE_LOST:
      return VulkanCommandShutdownResolveStatus::DEVICE_LOST;
    case VulkanCommandPollStatus::WRONG_EXECUTION_DOMAIN:
      return VulkanCommandShutdownResolveStatus::WRONG_EXECUTION_DOMAIN;
    case VulkanCommandPollStatus::WAIT_FAILED: return VulkanCommandShutdownResolveStatus::WAIT_FAILED;
    case VulkanCommandPollStatus::QUERY_FAILED: return VulkanCommandShutdownResolveStatus::QUERY_FAILED;
    case VulkanCommandPollStatus::COMPLETION_EVIDENCE_UNAVAILABLE:
      return VulkanCommandShutdownResolveStatus::COMPLETION_EVIDENCE_UNAVAILABLE;
    case VulkanCommandPollStatus::INVALID_COMMAND:
      return VulkanCommandShutdownResolveStatus::INVALID_OBLIGATION;
  }
  return VulkanCommandShutdownResolveStatus::TERMINAL_FAILURE;
}

VulkanCommandPollStatus VulkanCommandPool::ApplyCompletion(
    Slot& slot,
    VulkanCompletionPollStatus status,
    VulkanCommandShutdownFailurePhase phase) noexcept
{
  if (status == VulkanCompletionPollStatus::PENDING)
    return VulkanCommandPollStatus::PENDING;
  if (status == VulkanCompletionPollStatus::COMPLETE)
  {
    if (m_gpuTimestampCapture && m_timestampQueryPool != VK_NULL_HANDLE)
    {
      // Exact completion has already been observed. Request explicit availability as well so
      // an implementation/device discrepancy remains visible without WAIT or a host stall.
      std::array<uint64_t, 4> queryData{};
      const auto index = static_cast<uint32_t>(&slot - m_slots.data());
      const VkResult queryStatus = m_api.getQueryPoolResults(
          m_device, m_timestampQueryPool, index * 2, 2, sizeof(queryData), queryData.data(),
          2 * sizeof(uint64_t),
          VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
      const bool bothAvailable = queryData[1] != 0 && queryData[3] != 0;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
          queryStatus == VK_SUCCESS && bothAvailable ? KODI::UTILS::FlightEvent::COMPLETE
                                                     : KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(queryStatus),
          static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::GPU_TIMESTAMPS),
          {slot.instance.value, queryData[0], queryData[2], m_timestampValidBits,
           std::bit_cast<uint32_t>(m_timestampPeriod), m_queue.family, m_queue.index, index,
           slot.completion.timelineValue, m_identity.contextGeneration,
           queryData[1], queryData[3]});
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_COMMAND,
        KODI::UTILS::FlightEvent::COMPLETE, static_cast<uint16_t>(status),
        static_cast<uint16_t>(phase),
        {slot.instance.value, slot.origin.ownerIdentity, slot.origin.runtimeGeneration,
         slot.completion.timelineValue, slot.completion.presentationGeneration,
         slot.origin.executionContext.contextGeneration, 0, 0});
    TraceAcceptedCommand(slot.completion, slot.instance, slot.origin, slot.stage,
                         KODI::UTILS::FlightEvent::COMPLETE);
    ReleaseSlot(slot);
    return VulkanCommandPollStatus::COMPLETE;
  }
  slot.failure.phase = phase;
  slot.failure.submission = VulkanCommandSubmissionDisposition::SUBMITTED;
  slot.failure.completionStatus = status;
  if (status == VulkanCompletionPollStatus::DEVICE_LOST)
    return VulkanCommandPollStatus::DEVICE_LOST;
  if (status == VulkanCompletionPollStatus::WRONG_EXECUTION_DOMAIN)
    return VulkanCommandPollStatus::WRONG_EXECUTION_DOMAIN;
  if (status == VulkanCompletionPollStatus::WAIT_FAILED)
    return VulkanCommandPollStatus::WAIT_FAILED;
  return VulkanCommandPollStatus::QUERY_FAILED;
}

std::size_t VulkanCommandPool::FreeSlots() const noexcept
{
  return static_cast<std::size_t>(std::count_if(
      m_slots.begin(), m_slots.end(), [](const Slot& slot) {
        return slot.state == VulkanCommandSlotState::FREE;
      }));
}

bool VulkanCommandPool::IsQuiescent() const noexcept
{
  if (m_abandonedForDeviceTeardown)
    return false;
  return std::all_of(m_slots.begin(), m_slots.end(), [](const Slot& slot) {
    return slot.state == VulkanCommandSlotState::FREE;
  });
}

VulkanCommandSlotState VulkanCommandPool::State(std::size_t slot) const noexcept
{
  return slot < m_slots.size() ? m_slots[slot].state
                               : VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
}

VulkanCommandPool::Slot* VulkanCommandPool::Find(const VulkanCommandRecording& recording) noexcept
{
  if (m_abandonedForDeviceTeardown || !recording.IsValid() ||
      recording.executionContext != m_identity ||
      recording.slot >= m_slots.size() || m_slots[recording.slot].commandBuffer != recording.commandBuffer ||
      m_slots[recording.slot].instance != recording.instance ||
      m_slots[recording.slot].origin != recording.origin)
    return nullptr;
  return &m_slots[recording.slot];
}

const VulkanCommandPool::Slot* VulkanCommandPool::Find(
    const VulkanCommandRecording& recording) const noexcept
{
  if (m_abandonedForDeviceTeardown || !recording.IsValid() ||
      recording.executionContext != m_identity ||
      recording.slot >= m_slots.size() || m_slots[recording.slot].commandBuffer != recording.commandBuffer ||
      m_slots[recording.slot].instance != recording.instance ||
      m_slots[recording.slot].origin != recording.origin)
    return nullptr;
  return &m_slots[recording.slot];
}

VulkanCommandShutdownAction VulkanCommandPool::ShutdownAction(const Slot& slot) const noexcept
{
  if (m_abandonedForDeviceTeardown || !slot.instance.IsValid())
    return VulkanCommandShutdownAction::TERMINAL_FAILURE;

  switch (slot.state)
  {
    case VulkanCommandSlotState::FREE:
      return VulkanCommandShutdownAction::TERMINAL_FAILURE;
    case VulkanCommandSlotState::RECORDING:
      return VulkanCommandShutdownAction::CANCEL_RECORDING;
    case VulkanCommandSlotState::EXECUTABLE:
      return VulkanCommandShutdownAction::DISCARD_EXECUTABLE;
    case VulkanCommandSlotState::SUBMITTED_PENDING:
      if (!slot.completion.IsValid() || !m_completionAuthority ||
          IsTerminalCompletionFailure(slot.failure.completionStatus))
        return VulkanCommandShutdownAction::TERMINAL_FAILURE;
      return VulkanCommandShutdownAction::WAIT_EXACT_SUBMISSION;
    case VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE:
      if ((slot.failure.phase == VulkanCommandShutdownFailurePhase::MARKER_RESERVATION ||
           slot.failure.phase == VulkanCommandShutdownFailurePhase::COMMAND_SUBMISSION) &&
          slot.failure.submission == VulkanCommandSubmissionDisposition::NOT_SUBMITTED)
        return VulkanCommandShutdownAction::DISCARD_UNSUBMITTED_FAILURE;
      return VulkanCommandShutdownAction::TERMINAL_FAILURE;
  }
  return VulkanCommandShutdownAction::TERMINAL_FAILURE;
}

bool VulkanCommandPool::MatchesObligation(
    const Slot& slot, const VulkanCommandShutdownObligation& obligation) const noexcept
{
  return slot.instance == obligation.instance && slot.origin == obligation.origin &&
         slot.state == obligation.state &&
         ShutdownAction(slot) == obligation.action && SameToken(slot.completion, obligation.completion) &&
         slot.failure == obligation.failure;
}

void VulkanCommandPool::ReleaseSlot(Slot& slot) noexcept
{
  if (slot.state == VulkanCommandSlotState::SUBMITTED_PENDING)
  {
    const auto index = static_cast<std::size_t>(&slot - m_slots.data());
    const auto pending = std::find(m_pendingCompletionSlots.begin(),
                                   m_pendingCompletionSlots.end(), index);
    if (pending != m_pendingCompletionSlots.end())
    {
      *pending = m_pendingCompletionSlots.back();
      m_pendingCompletionSlots.pop_back();
    }
  }
  slot.state = VulkanCommandSlotState::FREE;
  slot.instance = {};
  slot.origin = {};
  slot.stage = KODI::UTILS::FlightVulkanCommandStage::UNCLASSIFIED;
  slot.completion = {};
  slot.failure = {};
  slot.firstCompletionPollRecorded = false;
  slot.firstPendingCompletionRecorded = false;
  slot.completionPollAttempts = 0;
  slot.completionPollPendingResults = 0;
  slot.firstCompletionPollNs = 0;
  slot.firstPendingCompletionPollNs = 0;
  slot.lastPendingCompletionPollNs = 0;
  slot.lastCompletionPollStartNs = 0;
  slot.maximumCompletionPollIntervalNs = 0;
}

void VulkanCommandPool::Reset() noexcept
{
  if (m_abandonedForDeviceTeardown)
    return;
  if (!IsQuiescent())
  {
    CLog::Log(LOGERROR,
              "VulkanCommandPool: refusing reset of a non-quiescent live pool");
    return;
  }
  if (m_timestampQueryPool != VK_NULL_HANDLE && m_device != VK_NULL_HANDLE)
    m_api.destroyQueryPool(m_device, m_timestampQueryPool, nullptr);
  m_timestampQueryPool = VK_NULL_HANDLE;
  m_gpuTimestampCapture = false;
  if (m_pool != VK_NULL_HANDLE && m_api.destroyCommandPool != nullptr)
    m_api.destroyCommandPool(m_device, m_pool, nullptr);
  m_pool = VK_NULL_HANDLE;
  m_completionAuthority = nullptr;
}

bool VulkanCommandPool::CanConsumeTerminalAuthority(
    const VulkanTerminalDeviceTeardownAuthority& authority) const noexcept
{
  return authority.IsValid() && authority.Device() == m_device &&
         authority.ExecutionContext() == m_identity && m_pool != VK_NULL_HANDLE &&
         m_api.destroyCommandPool != nullptr;
}

void VulkanCommandPool::DestroyAfterTerminalAuthority() noexcept
{
  if (m_timestampQueryPool != VK_NULL_HANDLE && m_device != VK_NULL_HANDLE)
    m_api.destroyQueryPool(m_device, m_timestampQueryPool, nullptr);
  m_timestampQueryPool = VK_NULL_HANDLE;
  m_gpuTimestampCapture = false;
  if (m_pool != VK_NULL_HANDLE && m_api.destroyCommandPool != nullptr &&
      m_device != VK_NULL_HANDLE)
    m_api.destroyCommandPool(m_device, m_pool, nullptr);
  m_abandonedForDeviceTeardown = true;
  m_pendingCompletionSlots.clear();
  m_pool = VK_NULL_HANDLE;
  m_completionAuthority = nullptr;
  m_device = VK_NULL_HANDLE;
  m_queueAuthority = nullptr;
  for (auto& slot : m_slots)
    slot.commandBuffer = VK_NULL_HANDLE;
}

} // namespace KODI::RENDERING::VULKAN
