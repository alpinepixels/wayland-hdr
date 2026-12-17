#pragma once

#include "../VulkanNativeRuntimeBuilder.h"
#include "VulkanTestFixtureHelpers.h"

#include <algorithm>
#include <cstring>
#include <functional>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace KODI::RENDERING::VULKAN::TEST
{
struct NativeGraphSubmission
{
  uint32_t commandBufferCount{};
  std::vector<uint64_t> waitValues;
  std::vector<VkSemaphore> waitSemaphores;
  std::vector<VkSemaphore> signalSemaphores;
  std::vector<VkPipelineStageFlags> waitStages;
  std::vector<uint64_t> signalValues;
};

struct NativeGraphPresentFence
{
  VkSwapchainKHR swapchain{};
  uint32_t imageIndex{};
  VkFence fence{};
};

struct NativeGraphState
{
  DrawFixtureState draw;
  uint64_t completedValue{};
  uint64_t lastTimelineSignalValue{};
  std::vector<uint64_t> timelineSignals;
  std::vector<NativeGraphSubmission> submissions;
  VkSemaphore waitedSemaphore{};
  uint64_t waitedValue{};
  uint64_t waitTimeout{};
  std::vector<uint64_t> waitedValues;
  uint64_t nextHandle{0x1000};
  VkResult swapchainCreateResult{VK_SUCCESS};
  void* beforeSwapchainCreateContext{};
  void (*beforeSwapchainCreate)(void*) noexcept{};
  bool autoComplete{true};
  bool completeOnExactShutdownWait{false};
  unsigned int exactShutdownWaitTimeouts{};
  VkResult counterResult{VK_SUCCESS};
  std::optional<VkResult> nextTimelineMarkerSubmitResult;
  std::optional<VkResult> nextCommandSubmitResult;
  unsigned int counterQueries{};
  VkResult waitResult{VK_SUCCESS};
  VkResult acquireResult{VK_SUCCESS};
  VkResult queuePresentResult{VK_SUCCESS};
  VkResult acquireFenceStatus{VK_SUCCESS};
  VkResult presentFenceStatus{VK_SUCCESS};
  std::optional<VkResult> nextPresentFenceStatus;
  std::vector<NativeGraphPresentFence> presentFences;
  std::vector<std::pair<VkFence, VkResult>> presentFenceStatusByFence;
  std::vector<std::pair<VkSwapchainKHR, VkResult>> presentFenceStatusBySwapchain;
  std::vector<std::pair<VkFence, VkResult>> presentFenceStatusQueries;
  VkResult presentFenceWaitResult{VK_SUCCESS};
  bool enableSwapchainMaintenance1{};
  unsigned int presentFenceCreates{};
  unsigned int presentFenceResets{};
  unsigned int presentFenceWaits{};
  unsigned int acquireFenceCreates{};
  std::vector<VkFence> acquireFences;
  unsigned int releasedSwapchainImages{};
  VkResult waitDeviceIdleResult{VK_SUCCESS};
  unsigned int waitCalls{};
  unsigned int instanceCreates{};
  unsigned int deviceCreates{};
  unsigned int surfaceCreates{};
  unsigned int surfaceDestroys{};
  unsigned int swapchainCreates{};
  unsigned int acquisitions{};
  unsigned int presents{};
  std::vector<VkSwapchainKHR> presentedSwapchains;
  unsigned int descriptorWrites{};
  unsigned int outputDrawCalls{};
  unsigned int pqOutputDrawCalls{};
  unsigned int fusedOutputDrawCalls{};
  std::function<void()> beforeFusedOutputDraw;
  unsigned int copyImageCalls{};
  unsigned int deviceWaitIdleCalls{};
  VkExtent2D surfaceExtent{64, 36};
  std::vector<VkSwapchainKHR> createdSwapchains;
  std::vector<VkSwapchainKHR> destroyedSwapchains;
  std::vector<VkSwapchainKHR> oldSwapchains;
  std::vector<std::string> shutdownEvents;
};

inline NativeGraphState* g_nativeGraphState{};
inline std::unordered_map<VkInstance, NativeGraphState*> g_nativeGraphStatesByInstance;
inline std::unordered_map<VkDevice, NativeGraphState*> g_nativeGraphStatesByDevice;
inline std::unordered_map<VkSurfaceKHR, NativeGraphState*> g_nativeGraphStatesBySurface;
inline std::unordered_map<VkSwapchainKHR, NativeGraphState*> g_nativeGraphStatesBySwapchain;
inline uint64_t g_nextNativeGraphDeviceHandle{0x700000};
inline uint64_t g_nextNativeGraphInstanceHandle{0x730000};
inline uint64_t g_nextNativeGraphSurfaceHandle{0x720000};
inline uint64_t g_nextSwapchainHandle{0x5000};
inline uint64_t g_nextSwapchainImageHandle{0x6000};

inline NativeGraphState* NativeGraphStateForDevice(VkDevice device) noexcept
{
  const auto it = g_nativeGraphStatesByDevice.find(device);
  return it == g_nativeGraphStatesByDevice.end() ? nullptr : it->second;
}

// Keeps both fake-runtime globals bound to storage whose lifetime is controlled by the caller.
// Nested bindings restore their live parent; the outermost binding restores the initially unbound
// state after the runtime object has been destroyed.
class ScopedNativeGraphStateBinding
{
public:
  ScopedNativeGraphStateBinding() noexcept
    : m_previousNative(nullptr),
      m_previousDraw(nullptr),
      m_boundNative(nullptr),
      m_boundDraw(nullptr),
      m_active(false)
  {
  }

  explicit ScopedNativeGraphStateBinding(NativeGraphState& state)
    : m_previousNative(g_nativeGraphState),
      m_previousDraw(g_state),
      m_boundNative(&state),
      m_boundDraw(&state.draw)
  {
    g_nativeGraphState = m_boundNative;
    g_state = m_boundDraw;
  }

  ScopedNativeGraphStateBinding(const ScopedNativeGraphStateBinding&) = delete;
  ScopedNativeGraphStateBinding& operator=(const ScopedNativeGraphStateBinding&) = delete;

  ScopedNativeGraphStateBinding(ScopedNativeGraphStateBinding&& other) noexcept
    : m_previousNative(other.m_previousNative),
      m_previousDraw(other.m_previousDraw),
      m_boundNative(other.m_boundNative),
      m_boundDraw(other.m_boundDraw),
      m_active(std::exchange(other.m_active, false))
  {
  }

  ScopedNativeGraphStateBinding& operator=(ScopedNativeGraphStateBinding&&) = delete;

  ~ScopedNativeGraphStateBinding()
  {
    if (!m_active)
      return;
    if (g_nativeGraphState == m_boundNative)
      g_nativeGraphState = m_previousNative;
    if (g_state == m_boundDraw)
      g_state = m_previousDraw;
  }

private:
  NativeGraphState* const m_previousNative;
  DrawFixtureState* const m_previousDraw;
  NativeGraphState* const m_boundNative;
  DrawFixtureState* const m_boundDraw;
  bool m_active{true};
};

class ScopedNativeRuntimeBuilderResult final : private ScopedNativeGraphStateBinding,
                                               public VulkanNativeRuntimeBuilderResult
{
public:
  ScopedNativeRuntimeBuilderResult() = default;

  ScopedNativeRuntimeBuilderResult(ScopedNativeGraphStateBinding&& binding,
                                  VulkanNativeRuntimeBuilderResult&& result)
    : ScopedNativeGraphStateBinding(std::move(binding)),
      VulkanNativeRuntimeBuilderResult(std::move(result))
  {
  }
};

template<class Handle>
inline Handle Opaque(uint64_t value)
{
  return reinterpret_cast<Handle>(static_cast<uintptr_t>(value));
}

inline uint64_t NextHandle() { return ++g_nativeGraphState->nextHandle; }

inline VKAPI_ATTR VkResult VKAPI_CALL InstanceVersion(uint32_t* version)
{
  *version = VK_API_VERSION_1_3;
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL InstanceExtensions(const char*, uint32_t* count,
                                                  VkExtensionProperties* props)
{
  constexpr const char* names[]{VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME,
                                VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
                                VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME};
  if (!props)
  {
    *count = g_nativeGraphState->enableSwapchainMaintenance1 ? 4 : 2;
    return VK_SUCCESS;
  }
  const uint32_t extensionCount = g_nativeGraphState->enableSwapchainMaintenance1 ? 4 : 2;
  for (uint32_t i = 0; i < extensionCount; ++i)
    std::strncpy(props[i].extensionName, names[i], VK_MAX_EXTENSION_NAME_SIZE);
  *count = extensionCount;
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo*,
                                             const VkAllocationCallbacks*, VkInstance* instance)
{
  ++g_nativeGraphState->instanceCreates;
  *instance = Opaque<VkInstance>(++g_nextNativeGraphInstanceHandle);
  g_nativeGraphStatesByInstance[*instance] = g_nativeGraphState;
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance instance,
                                                   const VkAllocationCallbacks*)
{
  const auto it = g_nativeGraphStatesByInstance.find(instance);
  if (it != g_nativeGraphStatesByInstance.end())
  {
    it->second->shutdownEvents.emplace_back("instance");
    g_nativeGraphStatesByInstance.erase(it);
  }
}
inline VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDevices(VkInstance, uint32_t* count,
                                                        VkPhysicalDevice* devices)
{
  if (!devices)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  *count = 1;
  devices[0] = Opaque<VkPhysicalDevice>(0x102);
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL EnumerateDeviceExtensions(VkPhysicalDevice, const char*,
                                                         uint32_t* count,
                                                         VkExtensionProperties* props)
{
  constexpr const char* names[]{VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME,
                                VK_KHR_SWAPCHAIN_EXTENSION_NAME,
                                VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME};
  if (!props)
  {
    *count = g_nativeGraphState->enableSwapchainMaintenance1 ? 3 : 2;
    return VK_SUCCESS;
  }
  const uint32_t extensionCount = g_nativeGraphState->enableSwapchainMaintenance1 ? 3 : 2;
  for (uint32_t i = 0; i < extensionCount; ++i)
    std::strncpy(props[i].extensionName, names[i], VK_MAX_EXTENSION_NAME_SIZE);
  *count = extensionCount;
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL PhysicalProperties(VkPhysicalDevice,
                                              VkPhysicalDeviceProperties2* properties)
{
  properties->properties.apiVersion = VK_API_VERSION_1_3;
  std::strncpy(properties->properties.deviceName, "deterministic-test-device",
               VK_MAX_PHYSICAL_DEVICE_NAME_SIZE);
  if (!properties->pNext)
    return;
  auto* header = static_cast<VkBaseOutStructure*>(properties->pNext);
  if (header->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT)
  {
    auto* drm = reinterpret_cast<VkPhysicalDeviceDrmPropertiesEXT*>(header);
    drm->hasRender = VK_TRUE;
    drm->renderMajor = 226;
    drm->renderMinor = 128;
  }
  else if (header->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES)
  {
    reinterpret_cast<VkPhysicalDeviceTimelineSemaphoreProperties*>(header)
        ->maxTimelineSemaphoreValueDifference = UINT64_MAX;
  }
}
inline VulkanNativeApi InstanceApi()
{
  return {InstanceVersion, InstanceExtensions, CreateInstance, DestroyInstance,
          EnumeratePhysicalDevices, EnumerateDeviceExtensions, PhysicalProperties};
}

inline VKAPI_ATTR void VKAPI_CALL QueueFamilies(VkPhysicalDevice, uint32_t* count,
                                         VkQueueFamilyProperties* props)
{
  if (!props)
  {
    *count = 1;
    return;
  }
  props[0] = {};
  props[0].queueFlags = VK_QUEUE_GRAPHICS_BIT;
  props[0].queueCount = 1;
  *count = 1;
}
inline VKAPI_ATTR VkBool32 VKAPI_CALL WaylandQueueSupport(VkPhysicalDevice, uint32_t, wl_display*)
{
  return VK_TRUE;
}
inline VKAPI_ATTR void VKAPI_CALL DeviceFeatures(VkPhysicalDevice, VkPhysicalDeviceFeatures2* features)
{
  auto* v12 = reinterpret_cast<VkPhysicalDeviceVulkan12Features*>(features->pNext);
  v12->hostQueryReset = VK_TRUE;
  v12->timelineSemaphore = VK_TRUE;
  auto* next = static_cast<VkBaseOutStructure*>(v12->pNext);
  if (next && next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR)
  {
    reinterpret_cast<VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR*>(next)
        ->swapchainMaintenance1 = VK_TRUE;
    next = static_cast<VkBaseOutStructure*>(next->pNext);
  }
  auto* v13 = reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(next);
  v13->dynamicRendering = VK_TRUE;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice, const VkDeviceCreateInfo*,
                                            const VkAllocationCallbacks*, VkDevice* device)
{
  auto& state = *g_nativeGraphState;
  ++state.deviceCreates;
  *device = Opaque<VkDevice>(++g_nextNativeGraphDeviceHandle);
  g_nativeGraphStatesByDevice[*device] = &state;
  RegisterDrawFixtureStateForDevice(*device, state.draw);
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice device,
                                                const VkAllocationCallbacks*)
{
  if (auto* const state = NativeGraphStateForDevice(device))
  {
    state->shutdownEvents.emplace_back("device");
    g_nativeGraphStatesByDevice.erase(device);
    UnregisterDrawFixtureStateForDevice(device);
  }
}
inline VKAPI_ATTR VkResult VKAPI_CALL WaitDeviceIdle(VkDevice)
{
  ++g_nativeGraphState->deviceWaitIdleCalls;
  g_nativeGraphState->shutdownEvents.emplace_back("device_idle");
  return g_nativeGraphState->waitDeviceIdleResult;
}
inline VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice, uint32_t, uint32_t, VkQueue* queue)
{
  *queue = Opaque<VkQueue>(0x104);
}
inline VKAPI_ATTR void VKAPI_CALL CmdBeginRendering(VkCommandBuffer, const VkRenderingInfo*) {}
inline VKAPI_ATTR void VKAPI_CALL CmdEndRendering(VkCommandBuffer) {}
inline VKAPI_ATTR void VKAPI_CALL CmdClearAttachments(
    VkCommandBuffer, uint32_t, const VkClearAttachment*,
    uint32_t, const VkClearRect*)
{
  g_state->events.emplace_back("ClearAttachments");
}
inline VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL DeviceProcAddress(VkDevice, const char* name)
{
  if (std::strcmp(name, "vkDeviceWaitIdle") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(WaitDeviceIdle);
  if (std::strcmp(name, "vkCmdBeginRendering") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(CmdBeginRendering);
  if (std::strcmp(name, "vkCmdEndRendering") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(CmdEndRendering);
  return nullptr;
}
inline VulkanDeviceNativeApi DeviceApi()
{
  return {QueueFamilies, WaylandQueueSupport, EnumerateDeviceExtensions, DeviceFeatures,
          PhysicalProperties, CreateDevice, DestroyDevice, GetDeviceQueue, DeviceProcAddress,
          WaitDeviceIdle};
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateTestSemaphore(VkDevice, const VkSemaphoreCreateInfo*,
                                                    const VkAllocationCallbacks*, VkSemaphore* out)
{
  *out = Opaque<VkSemaphore>(NextHandle());
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyTestSemaphore(VkDevice, VkSemaphore,
                                                 const VkAllocationCallbacks*) {}
inline VKAPI_ATTR VkResult VKAPI_CALL NativeGraphQueueSubmit(VkQueue, uint32_t,
                                                      const VkSubmitInfo* submits, VkFence)
{
  auto* const state = g_nativeGraphState;
  if (!state)
    return VK_ERROR_DEVICE_LOST;
  if (submits)
  {
    if (submits->commandBufferCount != 0 && state->nextCommandSubmitResult)
    {
      const auto result = *state->nextCommandSubmitResult;
      state->nextCommandSubmitResult.reset();
      if (result != VK_SUCCESS)
        return result;
    }
    if (submits->commandBufferCount == 0 && submits->signalSemaphoreCount != 0 &&
        submits->pNext && state->nextTimelineMarkerSubmitResult)
    {
      const auto result = *state->nextTimelineMarkerSubmitResult;
      state->nextTimelineMarkerSubmitResult.reset();
      if (result != VK_SUCCESS)
        return result;
    }
    NativeGraphSubmission submission;
    submission.commandBufferCount = submits->commandBufferCount;
    const auto* timeline = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(submits->pNext);
    for (uint32_t i = 0; i < submits->waitSemaphoreCount; ++i)
    {
      submission.waitSemaphores.emplace_back(submits->pWaitSemaphores[i]);
      submission.waitStages.emplace_back(submits->pWaitDstStageMask[i]);
      submission.waitValues.emplace_back(
          timeline && i < timeline->waitSemaphoreValueCount
              ? timeline->pWaitSemaphoreValues[i]
              : 0);
    }
    for (uint32_t s = 0; s < submits->signalSemaphoreCount; ++s)
    {
      submission.signalSemaphores.emplace_back(submits->pSignalSemaphores[s]);
      if (timeline && s < timeline->signalSemaphoreValueCount)
      {
        const auto value = timeline->pSignalSemaphoreValues[s];
        submission.signalValues.emplace_back(value);
        state->timelineSignals.push_back(value);
        state->lastTimelineSignalValue = std::max(state->lastTimelineSignalValue, value);
        if (state->autoComplete)
          state->completedValue = std::max(state->completedValue, value);
      }
      else
        submission.signalValues.emplace_back(0);
    }
    state->submissions.emplace_back(std::move(submission));
  }
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CounterValue(VkDevice, VkSemaphore, uint64_t* value)
{
  if (!g_nativeGraphState)
    return VK_ERROR_DEVICE_LOST;
  ++g_nativeGraphState->counterQueries;
  if (g_nativeGraphState->counterResult != VK_SUCCESS)
    return g_nativeGraphState->counterResult;
  *value = g_nativeGraphState->completedValue;
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL WaitTimelineSemaphores(
    VkDevice, const VkSemaphoreWaitInfo* info, uint64_t timeout)
{
  ++g_nativeGraphState->waitCalls;
  g_nativeGraphState->waitedSemaphore =
      info->semaphoreCount == 1 ? info->pSemaphores[0] : VK_NULL_HANDLE;
  g_nativeGraphState->waitedValue = info->semaphoreCount == 1 ? info->pValues[0] : 0;
  g_nativeGraphState->waitedValues.push_back(g_nativeGraphState->waitedValue);
  g_nativeGraphState->waitTimeout = timeout;
  if (g_nativeGraphState->waitResult != VK_SUCCESS)
    return g_nativeGraphState->waitResult;
  if (g_nativeGraphState->completeOnExactShutdownWait && info->semaphoreCount == 1 &&
      g_nativeGraphState->exactShutdownWaitTimeouts > 0)
  {
    --g_nativeGraphState->exactShutdownWaitTimeouts;
    return VK_TIMEOUT;
  }
  if (g_nativeGraphState->completeOnExactShutdownWait && info->semaphoreCount == 1)
    g_nativeGraphState->completedValue =
        std::max(g_nativeGraphState->completedValue, info->pValues[0]);
  return info->semaphoreCount == 1 &&
                 g_nativeGraphState->completedValue >= info->pValues[0]
             ? VK_SUCCESS
             : VK_TIMEOUT;
}
inline VulkanCompletionApi NativeGraphCompletionApi()
{
  return {CreateTestSemaphore, DestroyTestSemaphore, NativeGraphQueueSubmit, CounterValue,
          WaitTimelineSemaphores};
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateCommandPool(VkDevice, const VkCommandPoolCreateInfo*,
                                                 const VkAllocationCallbacks*, VkCommandPool* out)
{
  *out = Opaque<VkCommandPool>(NextHandle());
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyCommandPool(VkDevice, VkCommandPool,
                                              const VkAllocationCallbacks*) {}
inline VKAPI_ATTR VkResult VKAPI_CALL AllocateCommandBuffers(VkDevice,
                                                      const VkCommandBufferAllocateInfo* info,
                                                      VkCommandBuffer* out)
{
  for (uint32_t i = 0; i < info->commandBufferCount; ++i)
    out[i] = Opaque<VkCommandBuffer>(NextHandle());
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL ResetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags)
{
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer,
                                                  const VkCommandBufferBeginInfo*)
{
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL EndCommandBuffer(VkCommandBuffer) { return VK_SUCCESS; }
inline VulkanCommandNativeApi NativeGraphCommandApi()
{
  return {CreateCommandPool, DestroyCommandPool, AllocateCommandBuffers, ResetCommandBuffer,
          BeginCommandBuffer, EndCommandBuffer, NativeGraphQueueSubmit};
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateDescriptorLayout(VkDevice,
                                                      const VkDescriptorSetLayoutCreateInfo*,
                                                      const VkAllocationCallbacks*,
                                                      VkDescriptorSetLayout* out)
{
  *out = Opaque<VkDescriptorSetLayout>(NextHandle());
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyDescriptorLayout(VkDevice, VkDescriptorSetLayout,
                                                   const VkAllocationCallbacks*) {}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateDescriptorPool(VkDevice, const VkDescriptorPoolCreateInfo*,
                                                    const VkAllocationCallbacks*, VkDescriptorPool* out)
{
  *out = Opaque<VkDescriptorPool>(NextHandle());
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyDescriptorPool(VkDevice, VkDescriptorPool,
                                                 const VkAllocationCallbacks*) {}
inline VKAPI_ATTR VkResult VKAPI_CALL AllocateDescriptorSets(VkDevice,
                                                      const VkDescriptorSetAllocateInfo* info,
                                                      VkDescriptorSet* out)
{
  for (uint32_t i = 0; i < info->descriptorSetCount; ++i)
    out[i] = Opaque<VkDescriptorSet>(NextHandle());
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL FreeDescriptorSets(VkDevice, VkDescriptorPool, uint32_t,
                                                  const VkDescriptorSet*)
{
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL UpdateDescriptorSets(VkDevice, uint32_t count,
                                                const VkWriteDescriptorSet*, uint32_t,
                                                const VkCopyDescriptorSet*)
{
  g_nativeGraphState->descriptorWrites += count;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateTestSampler(VkDevice, const VkSamplerCreateInfo*,
                                                 const VkAllocationCallbacks*, VkSampler* out)
{
  *out = Opaque<VkSampler>(NextHandle());
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyTestSampler(VkDevice, VkSampler,
                                              const VkAllocationCallbacks*) {}
inline VulkanGuiDescriptorNativeApi GuiDescriptorApi()
{
  return {CreateDescriptorLayout, DestroyDescriptorLayout, CreateDescriptorPool,
          DestroyDescriptorPool, AllocateDescriptorSets, FreeDescriptorSets, UpdateDescriptorSets};
}
inline VulkanDescriptorNativeApi DescriptorApi()
{
  return {CreateDescriptorLayout, DestroyDescriptorLayout, CreateDescriptorPool,
          DestroyDescriptorPool, AllocateDescriptorSets, UpdateDescriptorSets,
          CreateTestSampler, DestroyTestSampler};
}
inline VulkanGuiSamplerNativeApi SamplerApi()
{
  return {CreateTestSampler, DestroyTestSampler};
}

inline VKAPI_ATTR VkResult VKAPI_CALL CreateWaylandSurface(VkInstance,
                                                    const VkWaylandSurfaceCreateInfoKHR*,
                                                    const VkAllocationCallbacks*,
                                                    VkSurfaceKHR* out)
{
  ++g_nativeGraphState->surfaceCreates;
  *out = Opaque<VkSurfaceKHR>(++g_nextNativeGraphSurfaceHandle);
  g_nativeGraphStatesBySurface[*out] = g_nativeGraphState;
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyWaylandSurface(VkInstance, VkSurfaceKHR surface,
                                                 const VkAllocationCallbacks*)
{
  const auto it = g_nativeGraphStatesBySurface.find(surface);
  if (it != g_nativeGraphStatesBySurface.end())
  {
    ++it->second->surfaceDestroys;
    it->second->shutdownEvents.emplace_back("surface");
    g_nativeGraphStatesBySurface.erase(it);
  }
}
inline VKAPI_ATTR VkResult VKAPI_CALL SurfaceCapabilities(VkPhysicalDevice, VkSurfaceKHR,
                                                   VkSurfaceCapabilitiesKHR* caps)
{
  *caps = {};
  caps->minImageCount = 1;
  caps->maxImageCount = 2;
  caps->currentExtent = g_nativeGraphState->surfaceExtent;
  caps->minImageExtent = {1, 1};
  caps->maxImageExtent = {4096, 4096};
  caps->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  caps->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
  caps->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  caps->supportedUsageFlags = VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL SurfaceFormats(VkPhysicalDevice, VkSurfaceKHR,
                                              uint32_t* count, VkSurfaceFormatKHR* formats)
{
  if (!formats)
  {
    *count = 1;
    return VK_SUCCESS;
  }
  formats[0] = {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_PASS_THROUGH_EXT};
  *count = 1;
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchain(VkDevice,
                                               const VkSwapchainCreateInfoKHR* info,
                                               const VkAllocationCallbacks*, VkSwapchainKHR* out)
{
  ++g_nativeGraphState->swapchainCreates;
  if (g_nativeGraphState->beforeSwapchainCreate)
  {
    const auto callback = g_nativeGraphState->beforeSwapchainCreate;
    g_nativeGraphState->beforeSwapchainCreate = nullptr;
    callback(g_nativeGraphState->beforeSwapchainCreateContext);
  }
  if (g_nativeGraphState->swapchainCreateResult != VK_SUCCESS)
    return g_nativeGraphState->swapchainCreateResult;
  *out = Opaque<VkSwapchainKHR>(++g_nextSwapchainHandle);
  g_nativeGraphStatesBySwapchain[*out] = g_nativeGraphState;
  g_nativeGraphState->createdSwapchains.push_back(*out);
  g_nativeGraphState->oldSwapchains.push_back(info->oldSwapchain);
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroySwapchain(VkDevice, VkSwapchainKHR swapchain,
                                            const VkAllocationCallbacks*)
{
  const auto it = g_nativeGraphStatesBySwapchain.find(swapchain);
  if (it != g_nativeGraphStatesBySwapchain.end())
  {
    it->second->shutdownEvents.emplace_back("swapchain");
    it->second->destroyedSwapchains.emplace_back(swapchain);
    g_nativeGraphStatesBySwapchain.erase(it);
  }
}
inline VKAPI_ATTR VkResult VKAPI_CALL SwapchainImages(VkDevice, VkSwapchainKHR, uint32_t* count,
                                               VkImage* images)
{
  if (!images)
  {
    *count = 2;
    return VK_SUCCESS;
  }
  images[0] = Opaque<VkImage>(++g_nextSwapchainImageHandle);
  images[1] = Opaque<VkImage>(++g_nextSwapchainImageHandle);
  *count = 2;
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateImageView(VkDevice, const VkImageViewCreateInfo*,
                                               const VkAllocationCallbacks*, VkImageView* out)
{
  *out = Opaque<VkImageView>(NextHandle());
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyImageView(VkDevice, VkImageView,
                                            const VkAllocationCallbacks*) {}
inline VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImage(VkDevice, VkSwapchainKHR, uint64_t,
                                                VkSemaphore, VkFence, uint32_t* index)
{
  ++g_nativeGraphState->acquisitions;
  *index = (g_nativeGraphState->acquisitions - 1) % 2;
  return g_nativeGraphState->acquireResult;
}
inline VKAPI_ATTR VkResult VKAPI_CALL QueuePresent(VkQueue, const VkPresentInfoKHR* presentInfo)
{
  ++g_nativeGraphState->presents;
  if (presentInfo && presentInfo->swapchainCount == 1 && presentInfo->pSwapchains)
  {
    g_nativeGraphState->presentedSwapchains.emplace_back(presentInfo->pSwapchains[0]);
    for (auto* next = static_cast<const VkBaseInStructure*>(presentInfo->pNext); next;
         next = next->pNext)
    {
      if (next->sType == VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR)
      {
        const auto* const fenceInfo =
            reinterpret_cast<const VkSwapchainPresentFenceInfoKHR*>(next);
        if (fenceInfo->swapchainCount == 1 && fenceInfo->pFences &&
            presentInfo->pImageIndices)
        {
          const VkFence fence = fenceInfo->pFences[0];
          g_nativeGraphState->presentFences.push_back(
              {presentInfo->pSwapchains[0], presentInfo->pImageIndices[0], fence});
          if (g_nativeGraphState->nextPresentFenceStatus)
          {
            g_nativeGraphState->presentFenceStatusByFence.emplace_back(
                fence, *g_nativeGraphState->nextPresentFenceStatus);
            g_nativeGraphState->nextPresentFenceStatus.reset();
          }
        }
        break;
      }
    }
  }
  return g_nativeGraphState->queuePresentResult;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreatePresentFence(VkDevice,
                                                         const VkFenceCreateInfo* info,
                                                         const VkAllocationCallbacks*, VkFence* out)
{
  *out = Opaque<VkFence>(NextHandle());
  if (info && (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0)
  {
    ++g_nativeGraphState->acquireFenceCreates;
    g_nativeGraphState->acquireFences.emplace_back(*out);
  }
  else
    ++g_nativeGraphState->presentFenceCreates;
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyPresentFence(VkDevice, VkFence,
                                                       const VkAllocationCallbacks*)
{
}
inline VKAPI_ATTR VkResult VKAPI_CALL ResetPresentFences(VkDevice, uint32_t count,
                                                          const VkFence* fences)
{
  for (uint32_t i = 0; i < count; ++i)
    if (std::find(g_nativeGraphState->acquireFences.begin(),
                  g_nativeGraphState->acquireFences.end(), fences[i]) ==
        g_nativeGraphState->acquireFences.end())
      ++g_nativeGraphState->presentFenceResets;
  return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL QueryPresentFence(VkDevice, VkFence fence)
{
  VkResult result = g_nativeGraphState->presentFenceStatus;
  if (std::find(g_nativeGraphState->acquireFences.begin(),
                g_nativeGraphState->acquireFences.end(), fence) !=
      g_nativeGraphState->acquireFences.end())
    result = g_nativeGraphState->acquireFenceStatus;
  else
  {
    const auto present = std::find_if(
        g_nativeGraphState->presentFences.rbegin(), g_nativeGraphState->presentFences.rend(),
        [fence](const auto& item) { return item.fence == fence; });
    if (present != g_nativeGraphState->presentFences.rend())
    {
      const auto exactStatus = std::find_if(
          g_nativeGraphState->presentFenceStatusByFence.rbegin(),
          g_nativeGraphState->presentFenceStatusByFence.rend(),
          [fence](const auto& item) { return item.first == fence; });
      if (exactStatus != g_nativeGraphState->presentFenceStatusByFence.rend())
        result = exactStatus->second;
      else
      {
        const auto status = std::find_if(
            g_nativeGraphState->presentFenceStatusBySwapchain.rbegin(),
            g_nativeGraphState->presentFenceStatusBySwapchain.rend(),
            [&present](const auto& item) { return item.first == present->swapchain; });
        if (status != g_nativeGraphState->presentFenceStatusBySwapchain.rend())
          result = status->second;
      }
    }
  }
  g_nativeGraphState->presentFenceStatusQueries.emplace_back(fence, result);
  return result;
}
inline VKAPI_ATTR VkResult VKAPI_CALL WaitPresentFence(VkDevice, uint32_t count,
                                                       const VkFence*, VkBool32,
                                                       uint64_t)
{
  ++g_nativeGraphState->presentFenceWaits;
  return g_nativeGraphState->presentFenceWaitResult;
}
inline VKAPI_ATTR VkResult VKAPI_CALL ReleaseSwapchainImages(
    VkDevice, const VkReleaseSwapchainImagesInfoKHR*)
{
  ++g_nativeGraphState->releasedSwapchainImages;
  return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL CopyImage(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout,
                                     uint32_t, const VkImageCopy*);
inline VKAPI_ATTR void VKAPI_CALL BindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout,
                                              uint32_t, uint32_t, const VkDescriptorSet*, uint32_t,
                                              const uint32_t*);
inline VKAPI_ATTR void VKAPI_CALL PushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags,
                                         uint32_t, uint32_t, const void*);
inline VKAPI_ATTR void VKAPI_CALL OutputDraw(VkCommandBuffer commandBuffer, uint32_t vertexCount,
                                      uint32_t instanceCount, uint32_t firstVertex,
                                      uint32_t firstInstance)
{
  ++g_nativeGraphState->outputDrawCalls;
  Draw(commandBuffer, vertexCount, instanceCount, firstVertex, firstInstance);
}
inline VKAPI_ATTR void VKAPI_CALL PqOutputDraw(VkCommandBuffer commandBuffer,
                                               uint32_t vertexCount,
                                               uint32_t instanceCount,
                                               uint32_t firstVertex,
                                               uint32_t firstInstance)
{
  ++g_nativeGraphState->pqOutputDrawCalls;
  Draw(commandBuffer, vertexCount, instanceCount, firstVertex, firstInstance);
}
inline VKAPI_ATTR void VKAPI_CALL FusedOutputDraw(VkCommandBuffer commandBuffer,
                                                  uint32_t vertexCount,
                                                  uint32_t instanceCount,
                                                  uint32_t firstVertex,
                                                  uint32_t firstInstance)
{
  if (g_nativeGraphState->beforeFusedOutputDraw)
    g_nativeGraphState->beforeFusedOutputDraw();
  ++g_nativeGraphState->fusedOutputDrawCalls;
  Draw(commandBuffer, vertexCount, instanceCount, firstVertex, firstInstance);
}
inline VulkanPqOutputNativeApi PqOutputApi()
{
  return {BeginRendering, EndRendering, BindPipeline, SetViewport, SetScissor,
          BindDescriptorSets, PushConstants, PqOutputDraw};
}
inline VulkanNativeRuntimeApis NativeApis()
{
  VulkanNativeRuntimeApis apis;
  apis.surface = {CreateWaylandSurface, DestroyWaylandSurface};
  apis.surfaceFacts = {SurfaceCapabilities, SurfaceFormats};
  apis.swapchain = {CreateSwapchain, DestroySwapchain, SwapchainImages, CreateTestSemaphore,
                    DestroyTestSemaphore, AcquireNextImage, QueuePresent};
  apis.swapchain.createFence = CreatePresentFence;
  apis.swapchain.destroyFence = DestroyPresentFence;
  apis.swapchain.resetFences = ResetPresentFences;
  apis.swapchain.getFenceStatus = QueryPresentFence;
  apis.swapchain.waitForFences = WaitPresentFence;
  apis.swapchain.releaseSwapchainImages = ReleaseSwapchainImages;
  apis.descriptors = DescriptorApi();
  apis.presentation = {PipelineBarrier, CopyImage};
  apis.output = {BeginRendering, EndRendering, BindPipeline, SetViewport, SetScissor,
                 BindDescriptorSets, PushConstants, OutputDraw};
  apis.fusedOutput = {BeginRendering, EndRendering, BindPipeline, SetViewport, SetScissor,
                      BindDescriptorSets, PushConstants, FusedOutputDraw};
  return apis;
}

inline VKAPI_ATTR void VKAPI_CALL CopyImage(VkCommandBuffer, VkImage, VkImageLayout, VkImage,
                                            VkImageLayout, uint32_t, const VkImageCopy*)
{
  ++g_nativeGraphState->copyImageCalls;
}
inline VKAPI_ATTR void VKAPI_CALL BindDescriptorSets(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout,
                                              uint32_t, uint32_t, const VkDescriptorSet*, uint32_t,
                                              const uint32_t*) {}
inline VKAPI_ATTR void VKAPI_CALL PushConstants(VkCommandBuffer, VkPipelineLayout, VkShaderStageFlags,
                                         uint32_t, uint32_t, const void*) {}

inline VulkanCompositionNativeApi CompositionApi()
{
  return {BeginRendering, EndRendering, BindPipeline, SetViewport, SetScissor,
          BindDescriptorSets, PushConstants,
          Draw};
}

inline KODI::VIDEO::VideoOutputContractGenerations OutputGenerations(uint64_t executionGeneration)
{
  return {1, 2, 3, 4, 5, 6, 7, executionGeneration, 8, 9};
}

inline VulkanOutputTransformContract OutputContract(
    const GraphicsExecutionContextIdentity& identity)
{
  VulkanOutputTransformContract contract;
  contract.inputTarget = {1, 1, 1, 1, 1, identity};
  contract.inputExecutionContext = identity;
  contract.inputExtent = {64, 36};
  contract.inputFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
  contract.inputLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  contract.inputMode = VulkanCompositionWorkingMode::SDR_LINEAR_BT709;
  contract.inputReferenceWhiteIsSdr = true;
  contract.inputPremultipliedAlpha = true;
  contract.surfaceEncoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
  contract.primaries = KODI::VIDEO::OutputColorPrimaries::BT709;
  contract.transfer = KODI::VIDEO::OutputColorTransfer::SDR;
  contract.range = KODI::VIDEO::OutputColorRange::FULL;
  contract.channelDepth = 8;
  contract.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  contract.outputWidth = 64;
  contract.outputHeight = 36;
  contract.targetFormat = KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  contract.sdrReferenceWhiteNits = 203.0F;
  contract.videoProvenance = OutputGenerations(identity.contextGeneration);
  return contract;
}

inline KODI::VIDEO::PresentationTargetIdentity PresentationIdentity(
    KODI::WINDOWING::PresentationSurfaceIdentity surface,
    KODI::WINDOWING::PresentationDrawableGeneration drawable)
{
  KODI::VIDEO::PresentationTargetOutputProjection projection{
      KODI::VIDEO::OutputSurfaceEncoding::SDR, KODI::VIDEO::OutputColorPrimaries::BT709,
      KODI::VIDEO::OutputColorTransfer::SDR, KODI::VIDEO::OutputColorRange::FULL,
      KODI::VIDEO::OutputEncoding::SDR_BT709};
  KODI::VIDEO::PresentationTargetFormatAlphaRequirements format{
      KODI::VIDEO::PresentationTargetComponentModel::RGB,
      KODI::VIDEO::PresentationTargetPrecisionRequirement::UNKNOWN,
      KODI::VIDEO::PresentationTargetAlphaRequirement::UNKNOWN};
  return {surface, drawable, projection, format};
}

inline KODI::VIDEO::OutputEnvironmentSnapshot OutputEnvironment(
    uint64_t displayGeneration = 1, uint64_t settingsGeneration = 1,
    float guiReferenceWhiteNits = 203.0F)
{
  KODI::VIDEO::OutputEnvironmentSnapshot environment;
  environment.rangeStatus = KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = KODI::VIDEO::OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = guiReferenceWhiteNits;
  environment.guiReferenceWhiteProvenance =
      KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = displayGeneration;
  environment.settingsGeneration = settingsGeneration;
  return environment;
}

inline VulkanNativeRuntimeRecipe GuiOnlyRecipe()
{
  VulkanNativeRuntimeRecipe recipe;
  const VulkanNativeOutputPolicyAuthority outputPolicyAuthority;
  recipe.outputPolicy = outputPolicyAuthority.Current();
  recipe.outputEnvironment = OutputEnvironment();
  recipe.foundation.instanceApi = InstanceApi();
  recipe.foundation.deviceApi = DeviceApi();
  recipe.foundation.display = Opaque<wl_display*>(0x401);
  recipe.foundation.commandCapacity = 16;
  recipe.foundation.completionApi = NativeGraphCompletionApi();
  recipe.foundation.commandApi = NativeGraphCommandApi();
  recipe.surface = Opaque<wl_surface*>(0x402);
  recipe.surfaceIdentity = {1};
  recipe.guiTargetGeneration = 1;
  recipe.guiPoolGeneration = 1;
  recipe.guiDescriptorCapacity = 16;
  recipe.samplerApi = SamplerApi();
  recipe.descriptorApi = GuiDescriptorApi();
  recipe.guiPipelineApi = PipelineApi();
  recipe.guiImageApi = ImageApi();
  recipe.guiOffscreenApi = OffscreenApi();
  recipe.guiDrawApi = {BeginRendering, EndRendering};
  recipe.guiDrawApi.clearAttachments = CmdClearAttachments;
  recipe.compositionPoolGeneration = 1;
  recipe.compositionPipelineApi = PipelineApi();
  recipe.compositionImageApi = ImageApi();
  recipe.compositionOffscreenApi = OffscreenApi();
  recipe.compositionApi = CompositionApi();
  recipe.outputPipelineApi = PipelineApi();
  recipe.outputImageApi = ImageApi();
  recipe.outputOffscreenApi = OffscreenApi();
  return recipe;
}

inline VulkanNativeRuntimeSnapshot GuiOnlySnapshot(const VulkanNativeRuntimeRecipe& recipe,
                                                   uint64_t drawableGeneration)
{
  const KODI::WINDOWING::PresentationSurfaceIdentity surface = recipe.surfaceIdentity;
  const KODI::WINDOWING::PresentationDrawableGeneration drawable{drawableGeneration};
  KODI::WINDOWING::PresentationGeometry geometry{{64, 36}, {64, 36}, {64, 36}, 1.0,
                                                  KODI::WINDOWING::PresentationGeneration{1},
                                                  drawable};
  return {recipe.foundation.display, recipe.surface, surface, drawable, geometry, {64, 36},
          recipe.foundation.expectedIdentity, recipe.outputEnvironment.Identity()};
}

inline VulkanNativeRuntimeBuilder::OutputResolver GuiOnlyOutputResolver(
    std::size_t sdrOutputTargetCount = 1)
{
  return [sdrOutputTargetCount](VulkanRuntimeBundle& bundle,
                                const VulkanNativeRuntimeSnapshot& snapshot)
             -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    auto* composition = bundle.CompositionGraph();
    if (!composition)
      return std::nullopt;
    VulkanRuntimeBundle::OutputRealizationInput output;
    const auto& policy = bundle.OutputPolicy();
    if (!policy || policy->encoding != KODI::VIDEO::OutputSurfaceEncoding::PQ)
      output.contract = OutputContract(composition->ExecutionContext());
    output.presentationGeneration = snapshot.drawableGeneration.value;
    output.presentationTargetIdentity =
        PresentationIdentity(snapshot.surfaceIdentity, snapshot.drawableGeneration);
    output.outputPipelineApi = PipelineApi();
    output.outputImageApi = ImageApi();
    output.outputOffscreenApi = OffscreenApi();
    output.sdrOutputTargetCount = sdrOutputTargetCount;
    return output;
  };
}

inline VulkanNativeRuntimeBuilder::OutputResolver PqInternalOutputResolver()
{
  return [](VulkanRuntimeBundle& bundle, const VulkanNativeRuntimeSnapshot&)
             -> std::optional<VulkanRuntimeBundle::OutputRealizationInput> {
    if (!bundle.OutputPolicy())
      return std::nullopt;
    const auto intent = bundle.OutputPolicy()->MakeRealizationIntent();
    if (!intent)
      return std::nullopt;
    VulkanRuntimeBundle::OutputRealizationInput output;
    output.intent = *intent;
    output.pqOutputApi = PqOutputApi();
    return output;
  };
}

inline ScopedNativeRuntimeBuilderResult BuildGuiOnlyRuntime(
    NativeGraphState& state, uint64_t drawableGeneration = 1,
    std::optional<VulkanNativeRuntimeRecipe> suppliedRecipe = std::nullopt,
    VkExtent2D extent = {64, 36}, VulkanRuntimeBundle* predecessor = nullptr,
    std::size_t sdrOutputTargetCount = 1)
{
  ScopedNativeGraphStateBinding binding{state};
  state.surfaceExtent = extent;
  state.draw.maxImageExtent = {extent.width, extent.height, 1};
  auto recipe = suppliedRecipe.value_or(GuiOnlyRecipe());
  auto snapshot = GuiOnlySnapshot(recipe, drawableGeneration);
  snapshot.geometry = {{static_cast<int>(extent.width), static_cast<int>(extent.height)},
                       {static_cast<int>(extent.width), static_cast<int>(extent.height)},
                       {static_cast<int>(extent.width), static_cast<int>(extent.height)}, 1.0,
                       KODI::WINDOWING::PresentationGeneration{drawableGeneration},
                       snapshot.drawableGeneration};
  snapshot.guiExtent = extent;
  auto apis = NativeApis();
  auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
      recipe, snapshot, GuiOnlyOutputResolver(sdrOutputTargetCount), apis, predecessor);
  return {std::move(binding), std::move(result)};
}
} // namespace KODI::RENDERING::VULKAN::TEST
