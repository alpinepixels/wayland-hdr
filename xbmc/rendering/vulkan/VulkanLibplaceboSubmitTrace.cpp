#include "VulkanLibplaceboSubmitTrace.h"

#include "utils/FlightRecorder.h"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace KODI::RENDERING::VULKAN
{
namespace
{
enum class Api : uint64_t
{
  QUEUE_SUBMIT = 1,
  QUEUE_SUBMIT2 = 2,
  QUEUE_SUBMIT2_KHR = 3
};
enum : uint16_t
{
  HEADER = 1,
  WAIT = 2,
  SIGNAL = 3,
  COMMAND = 4,
  SOURCE_BIND_BEGIN = 5,
  SOURCE_BIND_DETAIL = 6,
  SOURCE_BIND_END = 7,
  SUBMIT_FENCE = 8,
  EXECUTION_CONTEXT = 9,
  FULL_RESULT = 10,
  INTERCEPT_UNAVAILABLE = 11
};

template<typename Handle>
uint64_t H(Handle handle) noexcept
{
  if constexpr (std::is_pointer_v<Handle>)
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
  else
    return static_cast<uint64_t>(handle);
}

struct Context
{
  uint64_t executionId{};
  uint64_t contextGeneration{};
  uint64_t physicalDeviceIdentity{};
  VkInstance instance{};
  VkDevice device{};
  VkQueue queue{};
  VulkanQueueCoordinate coordinate{};
  PFN_vkGetInstanceProcAddr gipa{};
  PFN_vkGetDeviceProcAddr gdpa{};
  PFN_vkQueueSubmit submit{};
  PFN_vkQueueSubmit2 submit2{};
  PFN_vkQueueSubmit2KHR submit2khr{};
  std::atomic<uint64_t> sequence{0};
};

struct Registry
{
  std::mutex mutex;
  uint64_t next{1};
  std::unordered_map<uint64_t, std::shared_ptr<Context>> registrations;
  std::unordered_map<VkDevice, std::shared_ptr<Context>> devices;
  std::unordered_map<VkQueue, std::shared_ptr<Context>> queues;
};

Registry& R()
{
  static Registry registry;
  return registry;
}

std::shared_ptr<Context> ByDevice(VkDevice device) noexcept
{
  auto& r = R();
  std::lock_guard lock(r.mutex);
  auto it = r.devices.find(device);
  return it == r.devices.end() ? nullptr : it->second;
}

std::shared_ptr<Context> ByQueue(VkQueue queue) noexcept
{
  auto& r = R();
  std::lock_guard lock(r.mutex);
  auto it = r.queues.find(queue);
  return it == r.queues.end() ? nullptr : it->second;
}

bool HasInstanceProc(VkInstance instance, std::string_view name) noexcept
{
  auto& r = R();
  std::lock_guard lock(r.mutex);
  for (const auto& [_, context] : r.registrations)
  {
    if (context->instance != instance)
      continue;
    if ((name == "vkQueueSubmit" && context->submit != nullptr) ||
        (name == "vkQueueSubmit2" && context->submit2 != nullptr) ||
        (name == "vkQueueSubmit2KHR" && context->submit2khr != nullptr))
      return true;
  }
  return false;
}

void Record(uint16_t reason, VkResult result, const std::array<uint64_t, 12>& facts) noexcept
{
  KODI::UTILS::RecordFlightEvent(KODI::UTILS::FlightComponent::LIBPLACEBO_SUBMISSION,
                                 result == VK_SUCCESS ? KODI::UTILS::FlightEvent::SUBMIT
                                                      : KODI::UTILS::FlightEvent::REJECT,
                                 static_cast<uint16_t>(result), reason, facts);
}

void RecordSource(const Context& c, uint64_t sequence) noexcept
{
  const auto identity = KODI::UTILS::CurrentFlightVideoWorkIdentity();
  if (!identity)
    return;
  const auto facts = identity->Facts();
  Record(SOURCE_BIND_BEGIN, VK_SUCCESS,
         {c.executionId, sequence, facts[0], facts[1], facts[2], facts[3], facts[4], facts[5],
          facts[6], facts[7], facts[8], facts[9]});
  Record(SOURCE_BIND_DETAIL, VK_SUCCESS, {c.executionId, sequence, facts[10], facts[11]});
}

void RecordSourceEnd(const Context& c, uint64_t sequence) noexcept
{
  if (KODI::UTILS::CurrentFlightVideoWorkIdentity())
    Record(SOURCE_BIND_END, VK_SUCCESS, {c.executionId, sequence});
}

void RecordHeader(const Context& c,
                  VkQueue queue,
                  uint64_t sequence,
                  Api api,
                  uint32_t submits,
                  uint64_t commands,
                  uint64_t waits,
                  uint64_t signals,
                  uint64_t hostBegin,
                  VkResult result) noexcept
{
  Record(HEADER, result,
         {c.executionId, c.contextGeneration, H(queue), c.coordinate.family, c.coordinate.index,
          sequence, static_cast<uint64_t>(api), submits, commands, waits, signals, hostBegin});
}

VkResult VKAPI_CALL TraceQueueSubmit(VkQueue queue,
                                     uint32_t count,
                                     const VkSubmitInfo* infos,
                                     VkFence fence)
{
  auto c = ByQueue(queue);
  if (!c || !c->submit)
    return VK_ERROR_INITIALIZATION_FAILED;
  const uint64_t begin = KODI::UTILS::FlightRecorderMonotonicNowNs();
  const uint64_t sequence = c->sequence.fetch_add(1, std::memory_order_relaxed) + 1;
  uint64_t commandCount = 0, waitCount = 0, signalCount = 0;
  for (uint32_t s = 0; s < count; ++s)
  {
    const auto& i = infos[s];
    commandCount += i.commandBufferCount;
    waitCount += i.waitSemaphoreCount;
    signalCount += i.signalSemaphoreCount;
  }
  RecordSource(*c, sequence);
  const VkResult result = c->submit(queue, count, infos, fence);
  Record(FULL_RESULT, VK_SUCCESS, {c->executionId, sequence, static_cast<uint32_t>(result)});
  RecordHeader(*c, queue, sequence, Api::QUEUE_SUBMIT, count, commandCount, waitCount, signalCount,
               begin, result);
  Record(SUBMIT_FENCE, result, {c->executionId, sequence, H(fence)});
  for (uint32_t s = 0; s < count; ++s)
  {
    const auto& i = infos[s];
    const VkTimelineSemaphoreSubmitInfo* timeline = nullptr;
    for (auto* p = static_cast<const VkBaseInStructure*>(i.pNext); p; p = p->pNext)
      if (p->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO)
        timeline = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(p);
    for (uint32_t n = 0; n < i.commandBufferCount; ++n)
      Record(COMMAND, result,
             {c->executionId, sequence, s, n, H(i.pCommandBuffers[n]), 0, 0, 0, 0, 0, 0, 0});
    for (uint32_t n = 0; n < i.waitSemaphoreCount; ++n)
      Record(WAIT, result,
             {c->executionId, sequence, s, n, H(i.pWaitSemaphores[n]),
              timeline && n < timeline->waitSemaphoreValueCount ? timeline->pWaitSemaphoreValues[n]
                                                                : 0,
              i.pWaitDstStageMask[n], timeline != nullptr, 0, 0, 0, 0});
    for (uint32_t n = 0; n < i.signalSemaphoreCount; ++n)
      Record(SIGNAL, result,
             {c->executionId, sequence, s, n, H(i.pSignalSemaphores[n]),
              timeline && n < timeline->signalSemaphoreValueCount
                  ? timeline->pSignalSemaphoreValues[n]
                  : 0,
              0, timeline != nullptr, 0, 0, 0, 0});
  }
  RecordSourceEnd(*c, sequence);
  return result;
}

template<typename Submit>
VkResult Submit2Common(VkQueue queue,
                       uint32_t count,
                       const VkSubmitInfo2* infos,
                       VkFence fence,
                       Submit submit,
                       Api api)
{
  auto c = ByQueue(queue);
  if (!c || !submit)
    return VK_ERROR_INITIALIZATION_FAILED;
  const uint64_t begin = KODI::UTILS::FlightRecorderMonotonicNowNs();
  const uint64_t sequence = c->sequence.fetch_add(1, std::memory_order_relaxed) + 1;
  uint64_t commands = 0, waits = 0, signals = 0;
  for (uint32_t s = 0; s < count; ++s)
  {
    commands += infos[s].commandBufferInfoCount;
    waits += infos[s].waitSemaphoreInfoCount;
    signals += infos[s].signalSemaphoreInfoCount;
  }
  RecordSource(*c, sequence);
  const VkResult result = submit(queue, count, infos, fence);
  Record(FULL_RESULT, VK_SUCCESS, {c->executionId, sequence, static_cast<uint32_t>(result)});
  RecordHeader(*c, queue, sequence, api, count, commands, waits, signals, begin, result);
  Record(SUBMIT_FENCE, result, {c->executionId, sequence, H(fence)});
  for (uint32_t s = 0; s < count; ++s)
  {
    const auto& i = infos[s];
    for (uint32_t n = 0; n < i.commandBufferInfoCount; ++n)
      Record(COMMAND, result,
             {c->executionId, sequence, s, n, H(i.pCommandBufferInfos[n].commandBuffer), 0, 0, 0, 0,
              0, 0, 0});
    for (uint32_t n = 0; n < i.waitSemaphoreInfoCount; ++n)
      Record(WAIT, result,
             {c->executionId, sequence, s, n, H(i.pWaitSemaphoreInfos[n].semaphore),
              i.pWaitSemaphoreInfos[n].value, i.pWaitSemaphoreInfos[n].stageMask,
              i.pWaitSemaphoreInfos[n].deviceIndex, 1, 0, 0, 0});
    for (uint32_t n = 0; n < i.signalSemaphoreInfoCount; ++n)
      Record(SIGNAL, result,
             {c->executionId, sequence, s, n, H(i.pSignalSemaphoreInfos[n].semaphore),
              i.pSignalSemaphoreInfos[n].value, i.pSignalSemaphoreInfos[n].stageMask,
              i.pSignalSemaphoreInfos[n].deviceIndex, 1, 0, 0, 0});
  }
  RecordSourceEnd(*c, sequence);
  return result;
}

VkResult VKAPI_CALL TraceQueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2* i, VkFence f)
{
  auto c = ByQueue(q);
  return Submit2Common(q, n, i, f, c ? c->submit2 : nullptr, Api::QUEUE_SUBMIT2);
}
VkResult VKAPI_CALL TraceQueueSubmit2KHR(VkQueue q, uint32_t n, const VkSubmitInfo2* i, VkFence f)
{
  auto c = ByQueue(q);
  return Submit2Common(q, n, i, f, c ? c->submit2khr : nullptr, Api::QUEUE_SUBMIT2_KHR);
}

PFN_vkVoidFunction VKAPI_CALL TraceGetDeviceProcAddr(VkDevice device, const char* name)
{
  auto c = ByDevice(device);
  if (!c || !name || !c->gdpa)
    return nullptr;
  if (std::string_view{name} == "vkQueueSubmit")
    return reinterpret_cast<PFN_vkVoidFunction>(TraceQueueSubmit);
  if (std::string_view{name} == "vkQueueSubmit2")
    return c->submit2 ? reinterpret_cast<PFN_vkVoidFunction>(TraceQueueSubmit2) : nullptr;
  if (std::string_view{name} == "vkQueueSubmit2KHR")
    return c->submit2khr ? reinterpret_cast<PFN_vkVoidFunction>(TraceQueueSubmit2KHR) : nullptr;
  return c->gdpa(device, name);
}

PFN_vkVoidFunction VKAPI_CALL TraceGetInstanceProcAddr(VkInstance instance, const char* name)
{
  if (!name)
    return nullptr;
  const std::string_view function{name};
  if (HasInstanceProc(instance, function))
  {
    if (function == "vkQueueSubmit")
      return reinterpret_cast<PFN_vkVoidFunction>(TraceQueueSubmit);
    if (function == "vkQueueSubmit2")
      return reinterpret_cast<PFN_vkVoidFunction>(TraceQueueSubmit2);
    return reinterpret_cast<PFN_vkVoidFunction>(TraceQueueSubmit2KHR);
  }
  if (std::string_view{name} == "vkGetDeviceProcAddr")
    return reinterpret_cast<PFN_vkVoidFunction>(TraceGetDeviceProcAddr);
  return vkGetInstanceProcAddr(instance, name);
}
} // namespace

uint64_t RegisterLibplaceboSubmitTrace(VkInstance instance,
                                       VkDevice device,
                                       PFN_vkGetInstanceProcAddr gipa,
                                       VkQueue queue,
                                       VulkanQueueCoordinate coordinate,
                                       uint64_t executionId,
                                       uint64_t physicalDeviceIdentity,
                                       uint64_t contextGeneration) noexcept
{
  if (!instance || !device || !gipa || !queue || !executionId)
    return 0;
  std::shared_ptr<Context> c;
  try
  {
    c = std::make_shared<Context>();
  }
  catch (...)
  {
    return 0; // Observability allocation failure must fall back to native dispatch.
  }
  c->instance = instance;
  c->device = device;
  c->queue = queue;
  c->coordinate = coordinate;
  c->gipa = gipa;
  c->executionId = executionId;
  c->contextGeneration = contextGeneration;
  c->physicalDeviceIdentity = physicalDeviceIdentity;
  c->gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
  if (!c->gdpa)
    return 0;
  c->submit = reinterpret_cast<PFN_vkQueueSubmit>(c->gdpa(device, "vkQueueSubmit"));
  c->submit2 = reinterpret_cast<PFN_vkQueueSubmit2>(c->gdpa(device, "vkQueueSubmit2"));
  c->submit2khr = reinterpret_cast<PFN_vkQueueSubmit2KHR>(c->gdpa(device, "vkQueueSubmit2KHR"));
  if (!c->submit)
    return 0;
  auto& r = R();
  std::lock_guard lock(r.mutex);
  if (auto existing = r.devices.find(device); existing != r.devices.end())
  {
    const auto& shared = existing->second;
    if (shared->queue != queue || shared->coordinate != coordinate ||
        shared->contextGeneration != contextGeneration || shared->gipa != gipa)
      return 0;
    c = shared; // Same VkDevice/queue is one execution context, shared by libplacebo imports.
  }
  else if (r.queues.contains(queue))
    return 0;
  const uint64_t registration = r.next++;
  try
  {
    r.registrations.emplace(registration, c);
    r.devices.emplace(device, c);
    r.queues.emplace(queue, c);
  }
  catch (...)
  {
    r.registrations.erase(registration);
    r.devices.erase(device);
    r.queues.erase(queue);
    return 0;
  }
  Record(EXECUTION_CONTEXT, VK_SUCCESS,
         {executionId, physicalDeviceIdentity, contextGeneration, H(device), H(queue),
          coordinate.family, coordinate.index});
  return registration;
}

void UnregisterLibplaceboSubmitTrace(uint64_t id) noexcept
{
  auto& r = R();
  std::lock_guard lock(r.mutex);
  auto it = r.registrations.find(id);
  if (it == r.registrations.end())
    return;
  const auto context = it->second;
  r.registrations.erase(it);
  const bool stillRegistered =
      std::any_of(r.registrations.begin(), r.registrations.end(),
                  [&context](const auto& entry) { return entry.second == context; });
  if (!stillRegistered)
  {
    r.devices.erase(context->device);
    r.queues.erase(context->queue);
  }
}

PFN_vkGetInstanceProcAddr LibplaceboTraceGetInstanceProcAddr() noexcept
{
  return TraceGetInstanceProcAddr;
}
} // namespace KODI::RENDERING::VULKAN
