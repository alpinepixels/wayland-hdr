#include "VulkanCompletionAuthority.h"

#include "utils/FlightRecorder.h"

#include <array>
#include <cassert>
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

VulkanCompletionObserver::~VulkanCompletionObserver()
{
  // The foundation owns the native parents and must retain them if Stop fails.
  assert(!m_thread.joinable());
  assert(m_control == VK_NULL_HANDLE);
}

bool VulkanCompletionObserver::Start() noexcept
{
  if (m_thread.joinable() || !m_device || !m_api.create || !m_api.destroy ||
      !m_api.wait || !m_api.counter || !m_api.signal)
    return false;
  VkSemaphoreTypeCreateInfo type{};
  type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
  type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
  VkSemaphoreCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
  info.pNext = &type;
  if (m_api.create(m_device, &info, nullptr, &m_control) != VK_SUCCESS)
  {
    m_control = VK_NULL_HANDLE;
    return false;
  }
  try
  {
    m_thread = std::thread([this] { Run(); });
  }
  catch (...)
  {
    m_api.destroy(m_device, m_control, nullptr);
    m_control = VK_NULL_HANDLE;
    return false;
  }
  return true;
}

bool VulkanCompletionObserver::InterruptLocked() noexcept
{
  if (!m_waiting)
    return true;
  if (m_controlValue == UINT64_MAX)
    return false;
  VkSemaphoreSignalInfo signal{};
  signal.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO;
  signal.semaphore = m_control;
  signal.value = m_controlValue + 1;
  if (m_api.signal(m_device, &signal) != VK_SUCCESS)
    return false;
  m_controlValue = signal.value;
  return true;
}

bool VulkanCompletionObserver::Register(const VulkanCompletionToken& token, Notify notify) noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_thread.joinable() || m_stopping || m_failed || !token.IsValid() ||
      token.semaphore == m_control || !notify)
    return false;
  if (m_requested == token)
    return true;
  ++m_revision;
  m_requested = token;
  m_result.reset();
  m_notify = std::move(notify);
  if (!InterruptLocked())
  {
    m_failed = true;
    m_requested.reset();
    m_notify = {};
    return false;
  }
  m_changed.notify_one();
  return true;
}

bool VulkanCompletionObserver::Cancel() noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_requested)
    return !m_failed;
  ++m_revision;
  m_requested.reset();
  m_result.reset();
  m_notify = {};
  if (!InterruptLocked())
    m_failed = true;
  m_changed.notify_one();
  return !m_failed;
}

std::optional<VulkanCompletionPollStatus> VulkanCompletionObserver::Result(
    const VulkanCompletionToken& token) const noexcept
{
  std::lock_guard lock(m_mutex);
  if (m_requested != token)
    return std::nullopt;
  return m_result;
}

std::optional<VulkanCompletionToken> VulkanCompletionObserver::AwaitedToken() const noexcept
{
  std::lock_guard lock(m_mutex);
  if (!m_thread.joinable() || m_stopping || m_failed || m_result || !m_notify)
    return std::nullopt;
  return m_requested;
}

bool VulkanCompletionObserver::Stop(bool executionDrained) noexcept
{
  {
    std::lock_guard lock(m_mutex);
    m_stopping = true;
    m_requested.reset();
    m_notify = {};
    m_changed.notify_one();
    if (!InterruptLocked() && !executionDrained)
      return false; // Cannot assume a failed host signal released a native wait.
    // With exact execution drainage or terminal device authority, the original
    // accepted marker wait can return independently of the host control signal.
  }
  if (m_thread.joinable())
    m_thread.join();
  if (m_control)
  {
    m_api.destroy(m_device, m_control, nullptr);
    m_control = VK_NULL_HANDLE;
  }
  return true;
}

void VulkanCompletionObserver::Run() noexcept
{
  std::unique_lock lock(m_mutex);
  while (!m_stopping)
  {
    m_changed.wait(lock, [this] { return m_stopping || (m_requested && !m_result); });
    if (m_stopping)
      break;
    const auto token = *m_requested;
    const auto revision = m_revision;
    // Only this private semaphore is host-signaled. The execution timeline is never modified.
    const std::array<VkSemaphore, 2> semaphores{token.semaphore, m_control};
    if (m_controlValue == UINT64_MAX)
    {
      m_result = VulkanCompletionPollStatus::WAIT_FAILED;
      m_notify(token);
      continue;
    }
    const std::array<uint64_t, 2> values{token.timelineValue, m_controlValue + 1};
    VkSemaphoreWaitInfo wait{};
    wait.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wait.flags = VK_SEMAPHORE_WAIT_ANY_BIT;
    wait.semaphoreCount = static_cast<uint32_t>(semaphores.size());
    wait.pSemaphores = semaphores.data();
    wait.pValues = values.data();
    m_waiting = true;
    lock.unlock();
    const auto waited = m_api.wait(m_device, &wait, UINT64_MAX);
    // WAIT_ANY success is not proof of execution completion. Query the execution timeline.
    uint64_t counter{};
    const auto queried = waited == VK_SUCCESS
                             ? m_api.counter(m_device, token.semaphore, &counter)
                             : waited;
    lock.lock();
    m_waiting = false;
    if (m_stopping || revision != m_revision || !m_requested)
      continue;
    if (queried == VK_ERROR_DEVICE_LOST)
      m_result = VulkanCompletionPollStatus::DEVICE_LOST;
    else if (waited != VK_SUCCESS)
      m_result = VulkanCompletionPollStatus::WAIT_FAILED;
    else if (queried != VK_SUCCESS)
      m_result = VulkanCompletionPollStatus::QUERY_FAILED;
    else if (counter >= token.timelineValue)
      m_result = VulkanCompletionPollStatus::COMPLETE;
    else
      m_result = VulkanCompletionPollStatus::WAIT_FAILED; // No matching change or completion.
    // Serialize notification with cancellation. The callback is notification-only and must
    // not re-enter this observer. No owner/resource mutation occurs on this thread.
    m_notify(token);
  }
}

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
    m_lastValue(other.m_lastValue.load(std::memory_order_relaxed)),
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
    m_lastValue.store(other.m_lastValue.load(std::memory_order_relaxed),
                      std::memory_order_relaxed);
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
    VulkanCompletionToken& token,
    uint64_t* queueSubmissionSequence,
    VulkanGpuCompletionDependency* acceptedSubmission) noexcept
{
  return IssueMarkerImpl(token, queueSubmissionSequence, {}, acceptedSubmission);
}

VulkanCompletionIssueStatus VulkanCompletionAuthority::IssueMarkerImpl(
    VulkanCompletionToken& token, uint64_t* queueSubmissionSequence,
    const VulkanCompletionWaits& waits,
    VulkanGpuCompletionDependency* acceptedSubmission) noexcept
{
  token = {};
  if (acceptedSubmission)
    *acceptedSubmission = {};
  if (queueSubmissionSequence)
    *queueSubmissionSequence = 0;
  if (m_device == VK_NULL_HANDLE || m_queueAuthority == nullptr || m_semaphore == VK_NULL_HANDLE ||
      !m_identity.IsValid() || m_identity != m_queueAuthority->ExecutionContext())
    return VulkanCompletionIssueStatus::INVALID_AUTHORITY;

  const auto queue = m_queueAuthority->Queue(m_queue);
  auto lock = m_queueAuthority->Acquire(m_queue);
  if (!queue || !lock || !lock->IsHeld())
  {
    token = {};
    return VulkanCompletionIssueStatus::QUEUE_NOT_REGISTERED;
  }

  // Allocate under the same queue lock as the accepted signal submission,
  // including submissions that embed a marker in a command buffer submit.
  const auto status = ReserveMarker(token);
  if (status != VulkanCompletionIssueStatus::SUCCESS)
    return status;
  const uint64_t value = token.timelineValue;

  VkTimelineSemaphoreSubmitInfo timelineInfo{};
  timelineInfo.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
  timelineInfo.signalSemaphoreValueCount = 1;
  timelineInfo.pSignalSemaphoreValues = &value;
  VkSubmitInfo submitInfo{};
  submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submitInfo.pNext = &timelineInfo;
  std::array<VkSemaphore, 2> waitSemaphores{};
  std::array<uint64_t, 2> waitValues{};
  std::array<VkPipelineStageFlags, 2> waitStages{};
  uint32_t waitCount = 0;
  for (const auto& wait : waits)
  {
    if (wait.semaphore == VK_NULL_HANDLE)
      continue;
    waitSemaphores[waitCount] = wait.semaphore;
    waitValues[waitCount] = wait.value;
    waitStages[waitCount++] = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  }
  if (waitCount != 0)
  {
    timelineInfo.waitSemaphoreValueCount = waitCount;
    timelineInfo.pWaitSemaphoreValues = waitValues.data();
    submitInfo.waitSemaphoreCount = waitCount;
    submitInfo.pWaitSemaphores = waitSemaphores.data();
    submitInfo.pWaitDstStageMask = waitStages.data();
  }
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

  if (acceptedSubmission)
    *acceptedSubmission = VulkanGpuCompletionDependency{token};
  return VulkanCompletionIssueStatus::SUCCESS;
}

VulkanCompletionIssueStatus VulkanCompletionAuthority::IssueMarkerWithDependency(
    VulkanGpuCompletionDependency& dependency) noexcept
{
  dependency = {};
  VulkanCompletionToken token;
  const auto status = IssueMarker(token);
  if (status == VulkanCompletionIssueStatus::SUCCESS)
    dependency = VulkanGpuCompletionDependency{token};
  return status;
}

VulkanCompletionIssueStatus VulkanCompletionAuthority::IssueMarkerAfterWait(
    VulkanGpuCompletionDependency& dependency, VkSemaphore semaphore, uint64_t value) noexcept
{
  return IssueMarkerAfterWaits(dependency, {{{semaphore, value}, {}}});
}

VulkanCompletionIssueStatus VulkanCompletionAuthority::IssueMarkerAfterWaits(
    VulkanGpuCompletionDependency& dependency, const VulkanCompletionWaits& waits) noexcept
{
  dependency = {};
  if (waits[0].semaphore == VK_NULL_HANDLE ||
      (waits[1].semaphore != VK_NULL_HANDLE && waits[1].semaphore == waits[0].semaphore))
    return VulkanCompletionIssueStatus::INVALID_AUTHORITY;
  for (const auto& wait : waits)
  {
    if ((wait.semaphore == VK_NULL_HANDLE) != (wait.value == 0) ||
        (wait.semaphore != VK_NULL_HANDLE && wait.semaphore == m_semaphore))
      return VulkanCompletionIssueStatus::INVALID_AUTHORITY;
  }
  VulkanCompletionToken token;
  const auto status = IssueMarkerImpl(token, nullptr, waits);
  if (status == VulkanCompletionIssueStatus::SUCCESS)
  {
    dependency = VulkanGpuCompletionDependency{token};
    dependency.m_waits = waits;
  }
  return status;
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
  const uint64_t previous = m_lastValue.load(std::memory_order_relaxed);
  if (previous == UINT64_MAX)
    return VulkanCompletionIssueStatus::VALUE_EXHAUSTED;

  const uint64_t value = previous + 1;
  m_lastValue.store(value, std::memory_order_relaxed);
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
  if (!ValidateToken(token, failure) || token.timelineValue > LastAllocatedValue())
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
