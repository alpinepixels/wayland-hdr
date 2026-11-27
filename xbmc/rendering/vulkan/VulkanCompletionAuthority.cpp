#include "VulkanCompletionAuthority.h"

#include "utils/FlightRecorder.h"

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
} // namespace

VulkanCompletionAuthority::VulkanCompletionAuthority(
    VkDevice device,
    VulkanQueueAuthority& queueAuthority,
    GraphicsExecutionContextIdentity identity,
    VulkanQueueCoordinate queue,
    uint64_t maxTimelineSemaphoreValueDifference,
    VulkanCompletionApi api)
  : m_device(device),
    m_queueAuthority(&queueAuthority),
    m_identity(identity),
    m_queue(queue),
    m_api(api),
    m_maxTimelineSemaphoreValueDifference(maxTimelineSemaphoreValueDifference)
{
}

VulkanCompletionAuthority::~VulkanCompletionAuthority()
{
  Shutdown();
}

VulkanCompletionAuthority::VulkanCompletionAuthority(VulkanCompletionAuthority&& other) noexcept
  : m_device(other.m_device),
    m_queueAuthority(other.m_queueAuthority),
    m_identity(other.m_identity),
    m_queue(other.m_queue),
    m_api(other.m_api),
    m_semaphore(std::exchange(other.m_semaphore, VK_NULL_HANDLE)),
    m_lastValue(other.m_lastValue),
    m_maxTimelineSemaphoreValueDifference(other.m_maxTimelineSemaphoreValueDifference)
{
  other.m_device = VK_NULL_HANDLE;
  other.m_queueAuthority = nullptr;
  other.m_identity = {};
  other.m_queue = {};
  other.m_lastValue = 0;
  other.m_maxTimelineSemaphoreValueDifference = UINT64_MAX;
}

VulkanCompletionAuthority& VulkanCompletionAuthority::operator=(
    VulkanCompletionAuthority&& other) noexcept
{
  if (this != &other)
  {
    Shutdown();
    m_device = other.m_device;
    m_queueAuthority = other.m_queueAuthority;
    m_identity = other.m_identity;
    m_queue = other.m_queue;
    m_api = other.m_api;
    m_semaphore = std::exchange(other.m_semaphore, VK_NULL_HANDLE);
    m_lastValue = other.m_lastValue;
    m_maxTimelineSemaphoreValueDifference = other.m_maxTimelineSemaphoreValueDifference;
    other.m_device = VK_NULL_HANDLE;
    other.m_queueAuthority = nullptr;
    other.m_identity = {};
    other.m_queue = {};
    other.m_lastValue = 0;
    other.m_maxTimelineSemaphoreValueDifference = UINT64_MAX;
  }
  return *this;
}

VulkanCompletionCreateStatus VulkanCompletionAuthority::Initialize() noexcept
{
  if (m_device == VK_NULL_HANDLE || m_queueAuthority == nullptr || !m_identity.IsValid() ||
      m_identity != m_queueAuthority->ExecutionContext() ||
      m_identity.backendType != GraphicsBackendType::VULKAN)
    return VulkanCompletionCreateStatus::INVALID_EXECUTION_DOMAIN;
  if (!m_queueAuthority->Contains(m_queue))
    return VulkanCompletionCreateStatus::GRAPHICS_QUEUE_NOT_REGISTERED;
  if (m_api.createSemaphore == nullptr || m_api.destroySemaphore == nullptr ||
      m_api.queueSubmit == nullptr || m_api.getSemaphoreCounterValue == nullptr ||
      m_api.waitSemaphores == nullptr)
    return VulkanCompletionCreateStatus::SEMAPHORE_CREATION_FAILED;

  VkSemaphoreTypeCreateInfo timelineInfo{};
  timelineInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
  timelineInfo.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  timelineInfo.initialValue = 0;
  VkSemaphoreCreateInfo createInfo{};
  createInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
  createInfo.pNext = &timelineInfo;
  if (m_api.createSemaphore(m_device, &createInfo, nullptr, &m_semaphore) != VK_SUCCESS)
    return VulkanCompletionCreateStatus::SEMAPHORE_CREATION_FAILED;
  return VulkanCompletionCreateStatus::SUCCESS;
}

VulkanCompletionIssueStatus VulkanCompletionAuthority::IssueMarker(
    VulkanCompletionToken& token, uint64_t* queueSubmissionSequence) noexcept
{
  if (queueSubmissionSequence)
    *queueSubmissionSequence = 0;
  const auto status = ReserveMarker(token);
  if (status != VulkanCompletionIssueStatus::SUCCESS)
    return status;

  const uint64_t value = token.timelineValue;
  const auto queue = m_queueAuthority->Queue(m_queue);
  auto lock = m_queueAuthority->Acquire(m_queue);
  if (!queue || !lock || !lock->IsHeld())
  {
    token = {};
    return VulkanCompletionIssueStatus::QUEUE_NOT_REGISTERED;
  }

  VkTimelineSemaphoreSubmitInfo timelineInfo{};
  timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
  timelineInfo.signalSemaphoreValueCount = 1;
  timelineInfo.pSignalSemaphoreValues = &value;
  VkSubmitInfo submitInfo{};
  submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submitInfo.pNext = &timelineInfo;
  submitInfo.signalSemaphoreCount = 1;
  submitInfo.pSignalSemaphores = &m_semaphore;
  const uint64_t submitSequence = KODI::UTILS::FlightRecorderIsEnabled()
                                      ? m_queueAuthority->NextSubmissionSequence(m_queue)
                                      : 0;
  if (queueSubmissionSequence)
    *queueSubmissionSequence = submitSequence;
  const VkResult result = m_api.queueSubmit(*queue, 1, &submitInfo, VK_NULL_HANDLE);
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
        result == VK_SUCCESS ? KODI::UTILS::FlightEvent::SUBMIT
                             : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(result),
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::COMPLETION_MARKER),
        {submitSequence, HandleValue(*queue),
         m_queue.family, m_queue.index, 0, 0, 0, m_identity.contextGeneration, UINT64_MAX, 0,
         1, value});
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VULKAN_SUBMISSION,
        result == VK_SUCCESS ? KODI::UTILS::FlightEvent::SUBMIT
                             : KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(result),
        static_cast<uint16_t>(KODI::UTILS::FlightVulkanSubmitReason::SIGNAL_TIMELINE),
        {submitSequence, HandleValue(*queue), 0, value, 0,
         HandleValue(m_semaphore), value, 0,
         m_queue.family, m_queue.index, m_identity.contextGeneration, 0});
  }
  if (result != VK_SUCCESS)
  {
    token = {};
    return result == VK_ERROR_DEVICE_LOST ? VulkanCompletionIssueStatus::DEVICE_LOST
                                          : VulkanCompletionIssueStatus::QUEUE_SUBMIT_FAILED;
  }

  return VulkanCompletionIssueStatus::SUCCESS;
}

VulkanCompletionIssueStatus VulkanCompletionAuthority::ReserveMarker(
    VulkanCompletionToken& token) noexcept
{
  token = {};
  if (m_device == VK_NULL_HANDLE || m_queueAuthority == nullptr || m_semaphore == VK_NULL_HANDLE ||
      !m_identity.IsValid() || m_identity != m_queueAuthority->ExecutionContext())
    return VulkanCompletionIssueStatus::INVALID_AUTHORITY;
  if (!m_queueAuthority->Contains(m_queue))
    return VulkanCompletionIssueStatus::QUEUE_NOT_REGISTERED;
  if (m_lastValue == UINT64_MAX)
    return VulkanCompletionIssueStatus::VALUE_EXHAUSTED;

  const uint64_t value = ++m_lastValue;
  uint64_t current{};
  const VkResult query = m_api.getSemaphoreCounterValue(m_device, m_semaphore, &current);
  if (query != VK_SUCCESS)
    return query == VK_ERROR_DEVICE_LOST ? VulkanCompletionIssueStatus::DEVICE_LOST
                                         : VulkanCompletionIssueStatus::TIMELINE_QUERY_FAILED;
  if (value <= current || value - current > m_maxTimelineSemaphoreValueDifference)
    return VulkanCompletionIssueStatus::TIMELINE_WINDOW_EXCEEDED;
  token = {m_identity, m_queue, m_semaphore, value};
  return VulkanCompletionIssueStatus::SUCCESS;
}

VulkanCompletionPollStatus VulkanCompletionAuthority::Poll(
    const VulkanCompletionToken& token) const noexcept
{
  uint64_t observedCounter{};
  return Poll(token, observedCounter);
}

VulkanCompletionPollStatus VulkanCompletionAuthority::Poll(
    const VulkanCompletionToken& token, uint64_t& observedCounter) const noexcept
{
  VulkanCompletionPollStatus failure{};
  if (!ValidateToken(token, failure))
    return failure;

  uint64_t counter{};
  const VkResult result = m_api.getSemaphoreCounterValue(m_device, m_semaphore, &counter);
  if (result != VK_SUCCESS)
    return result == VK_ERROR_DEVICE_LOST ? VulkanCompletionPollStatus::DEVICE_LOST
                                          : VulkanCompletionPollStatus::QUERY_FAILED;
  observedCounter = counter;
  return counter >= token.timelineValue ? VulkanCompletionPollStatus::COMPLETE
                                        : VulkanCompletionPollStatus::PENDING;
}

VulkanCompletionPollStatus VulkanCompletionAuthority::Wait(
    const VulkanCompletionToken& token, uint64_t timeoutNanoseconds) const noexcept
{
  VulkanCompletionPollStatus failure{};
  if (!ValidateToken(token, failure))
    return failure;
  if (m_device == VK_NULL_HANDLE || m_api.waitSemaphores == nullptr)
    return VulkanCompletionPollStatus::WAIT_FAILED;

  VkSemaphoreWaitInfo waitInfo{};
  waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
  waitInfo.semaphoreCount = 1;
  waitInfo.pSemaphores = &m_semaphore;
  waitInfo.pValues = &token.timelineValue;
  const VkResult result = m_api.waitSemaphores(m_device, &waitInfo, timeoutNanoseconds);
  if (result == VK_SUCCESS)
    return VulkanCompletionPollStatus::COMPLETE;
  if (result == VK_TIMEOUT)
    return VulkanCompletionPollStatus::PENDING;
  if (result == VK_ERROR_DEVICE_LOST)
    return VulkanCompletionPollStatus::DEVICE_LOST;
  return VulkanCompletionPollStatus::WAIT_FAILED;
}

VulkanCompletionPollStatus VulkanCompletionAuthority::WaitForExactProgress(
    const VulkanCompletionToken& token,
    uint64_t timeoutNanoseconds,
    VulkanCompletionProgressObservation* observation) const noexcept
{
  if (observation)
    *observation = {};

  uint64_t counter{};
  const auto status = Poll(token, counter);
  if (status != VulkanCompletionPollStatus::COMPLETE &&
      status != VulkanCompletionPollStatus::PENDING)
    return status;

  if (observation)
  {
    observation->counterAtEntry = counter;
    observation->counterObserved = true;
    observation->awaitedCounter = token.timelineValue;
  }
  if (status == VulkanCompletionPollStatus::COMPLETE)
    return status;

  if (observation)
    observation->waitIssued = true;
  // Completion between Poll and Wait satisfies this same marker immediately.
  return Wait(token, timeoutNanoseconds);
}

VulkanCompletionPollStatus VulkanCompletionAuthority::WaitForProgress(
    uint64_t timeoutNanoseconds,
    VulkanCompletionProgressObservation* observation) const noexcept
{
  if (observation)
    *observation = {};
  if (m_device == VK_NULL_HANDLE || m_semaphore == VK_NULL_HANDLE ||
      m_api.getSemaphoreCounterValue == nullptr || m_api.waitSemaphores == nullptr)
    return VulkanCompletionPollStatus::WAIT_FAILED;

  uint64_t current{};
  const VkResult query = m_api.getSemaphoreCounterValue(m_device, m_semaphore, &current);
  if (query != VK_SUCCESS)
    return query == VK_ERROR_DEVICE_LOST ? VulkanCompletionPollStatus::DEVICE_LOST
                                         : VulkanCompletionPollStatus::QUERY_FAILED;
  if (observation)
  {
    observation->counterAtEntry = current;
    observation->counterObserved = true;
  }
  if (current == UINT64_MAX)
    return VulkanCompletionPollStatus::COMPLETE;

  // Progress that lands between the query and the wait satisfies the wait immediately.
  const uint64_t next = current + 1;
  if (observation)
  {
    observation->awaitedCounter = next;
    observation->waitIssued = true;
  }
  VkSemaphoreWaitInfo waitInfo{};
  waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
  waitInfo.semaphoreCount = 1;
  waitInfo.pSemaphores = &m_semaphore;
  waitInfo.pValues = &next;
  const VkResult result = m_api.waitSemaphores(m_device, &waitInfo, timeoutNanoseconds);
  if (result == VK_SUCCESS)
    return VulkanCompletionPollStatus::COMPLETE;
  if (result == VK_TIMEOUT)
    return VulkanCompletionPollStatus::PENDING;
  if (result == VK_ERROR_DEVICE_LOST)
    return VulkanCompletionPollStatus::DEVICE_LOST;
  return VulkanCompletionPollStatus::WAIT_FAILED;
}

bool VulkanCompletionAuthority::ValidateToken(
    const VulkanCompletionToken& token, VulkanCompletionPollStatus& failure) const noexcept
{
  if (!token.IsValid() || m_semaphore == VK_NULL_HANDLE || token.semaphore != m_semaphore ||
      token.queue != m_queue)
  {
    failure = VulkanCompletionPollStatus::INVALID_TOKEN;
    return false;
  }
  if (token.executionContext != m_identity)
  {
    failure = VulkanCompletionPollStatus::WRONG_EXECUTION_DOMAIN;
    return false;
  }
  return true;
}

std::optional<VulkanGpuCompletionDependency>
VulkanCompletionAuthority::AcceptedSubmissionDependency(
    const VulkanCompletionToken& token) const noexcept
{
  VulkanCompletionPollStatus failure{};
  if (!ValidateToken(token, failure) || token.timelineValue > m_lastValue)
    return std::nullopt;
  return VulkanGpuCompletionDependency{token};
}

void VulkanCompletionAuthority::Shutdown() noexcept
{
  if (m_semaphore != VK_NULL_HANDLE && m_api.destroySemaphore != nullptr &&
      m_device != VK_NULL_HANDLE)
    m_api.destroySemaphore(m_device, m_semaphore, nullptr);
  m_semaphore = VK_NULL_HANDLE;
}

} // namespace KODI::RENDERING::VULKAN
