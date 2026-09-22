#include "VulkanCommandPool.h"

#include "utils/log.h"

#include <algorithm>
#include <utility>

namespace KODI::RENDERING::VULKAN
{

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
    m_slots(std::move(other.m_slots)),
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
    if (m_pool != VK_NULL_HANDLE && !IsQuiescent())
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
    m_slots = std::move(other.m_slots);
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
  return VulkanCommandPoolCreateStatus::SUCCESS;
}

VulkanCommandBeginStatus VulkanCommandPool::Begin(
    VulkanCommandRecording& recording, const GraphicsExecutionContextIdentity& identity) noexcept
{
  recording = {};
  if (identity != m_identity)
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
  m_lastSubmitAttempted = false;
  m_lastSubmitResult = VK_SUCCESS;
  VkCommandBufferBeginInfo beginInfo{};
  beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  if (m_api.beginCommandBuffer(it->commandBuffer, &beginInfo) != VK_SUCCESS)
    return VulkanCommandBeginStatus::BEGIN_FAILED;
  it->state = VulkanCommandSlotState::RECORDING;
  recording = {slotIndex, it->commandBuffer, m_identity};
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
  slot->state = VulkanCommandSlotState::FREE;
  slot->completion = {};
  return VulkanCommandAbortStatus::SUCCESS;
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
  token = {};
  if (identity != m_identity || completion.ExecutionContext() != m_identity)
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
  const VkResult result = m_api.queueSubmit(*queue, 1, &submitInfo, VK_NULL_HANDLE);
  m_lastSubmitResult = result;
  if (result != VK_SUCCESS)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    return result == VK_ERROR_DEVICE_LOST ? VulkanCommandSubmitStatus::DEVICE_LOST
                                          : VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED;
  }
  lock.reset();
  m_completionAuthority = &completion;

  if (completion.IssueMarker(token) != VulkanCompletionIssueStatus::SUCCESS)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    return VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED;
  }
  slot->completion = token;
  slot->state = VulkanCommandSlotState::SUBMITTED_PENDING;
  return VulkanCommandSubmitStatus::SUCCESS;
}

VulkanCommandSubmitStatus VulkanCommandPool::Submit(
    const VulkanCommandRecording& recording,
    const GraphicsExecutionContextIdentity& identity,
    VulkanCompletionAuthority& completion,
    const VulkanCommandSubmitSynchronization& synchronization,
    VulkanCompletionToken& token) noexcept
{
  token = {};
  if (identity != m_identity || completion.ExecutionContext() != m_identity)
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

  VulkanCompletionToken reservedToken;
  if (completion.ReserveMarker(reservedToken) != VulkanCompletionIssueStatus::SUCCESS)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    return VulkanCommandSubmitStatus::COMPLETION_MARKER_FAILED;
  }

  std::vector<VkSemaphore> waitSemaphores;
  std::vector<VkPipelineStageFlags> waitStages;
  waitSemaphores.reserve(synchronization.waitCount);
  waitStages.reserve(synchronization.waitCount);
  for (uint32_t i = 0; i < synchronization.waitCount; ++i)
  {
    waitSemaphores.push_back(synchronization.waits[i].semaphore);
    waitStages.push_back(synchronization.waits[i].stageMask);
  }
  std::vector<VkSemaphore> signalSemaphores;
  std::vector<uint64_t> waitSemaphoreValues(synchronization.waitCount, 0);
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
  const VkResult result = m_api.queueSubmit(*queue, 1, &submitInfo, VK_NULL_HANDLE);
  m_lastSubmitResult = result;
  if (result != VK_SUCCESS)
  {
    slot->state = VulkanCommandSlotState::SUBMITTED_EVIDENCE_UNAVAILABLE;
    return result == VK_ERROR_DEVICE_LOST ? VulkanCommandSubmitStatus::DEVICE_LOST
                                          : VulkanCommandSubmitStatus::QUEUE_SUBMIT_FAILED;
  }
  lock.reset();
  m_completionAuthority = &completion;

  token = reservedToken;
  slot->completion = token;
  slot->state = VulkanCommandSlotState::SUBMITTED_PENDING;
  return VulkanCommandSubmitStatus::SUCCESS;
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
  return ApplyCompletion(*slot, m_completionAuthority->Poll(slot->completion));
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
                         m_completionAuthority->Wait(slot->completion, timeoutNanoseconds));
}

VulkanCommandPollStatus VulkanCommandPool::ApplyCompletion(
    Slot& slot, VulkanCompletionPollStatus status) noexcept
{
  if (status == VulkanCompletionPollStatus::PENDING)
    return VulkanCommandPollStatus::PENDING;
  if (status == VulkanCompletionPollStatus::COMPLETE)
  {
    slot.state = VulkanCommandSlotState::FREE;
    slot.completion = {};
    return VulkanCommandPollStatus::COMPLETE;
  }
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
  if (!recording.IsValid() || recording.executionContext != m_identity ||
      recording.slot >= m_slots.size() || m_slots[recording.slot].commandBuffer != recording.commandBuffer)
    return nullptr;
  return &m_slots[recording.slot];
}

const VulkanCommandPool::Slot* VulkanCommandPool::Find(
    const VulkanCommandRecording& recording) const noexcept
{
  if (!recording.IsValid() || recording.executionContext != m_identity ||
      recording.slot >= m_slots.size() || m_slots[recording.slot].commandBuffer != recording.commandBuffer)
    return nullptr;
  return &m_slots[recording.slot];
}

void VulkanCommandPool::Reset() noexcept
{
  if (!IsQuiescent())
  {
    CLog::Log(LOGERROR,
              "VulkanCommandPool: refusing reset of a non-quiescent live pool");
    return;
  }
  if (m_pool != VK_NULL_HANDLE && m_api.destroyCommandPool != nullptr)
    m_api.destroyCommandPool(m_device, m_pool, nullptr);
  m_pool = VK_NULL_HANDLE;
  m_completionAuthority = nullptr;
}

void VulkanCommandPool::AbandonForDeviceTeardown() noexcept
{
  // This is deliberately separate from Reset(): no live-device caller may use this path.
  m_pool = VK_NULL_HANDLE;
  m_completionAuthority = nullptr;
  m_device = VK_NULL_HANDLE;
  m_queueAuthority = nullptr;
  m_identity = {};
  m_queue = {};
  m_slots.clear();
}

} // namespace KODI::RENDERING::VULKAN
