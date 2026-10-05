#include "VulkanDecodeBridge.h"

#include "VulkanDecodeCapability.h"

extern "C"
{
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
}

#include <algorithm>
#include <utility>

namespace KODI::RENDERING::VULKAN::DECODE
{
namespace
{
struct DeviceContextState
{
  std::vector<std::string> instanceExtensions;
  std::vector<std::string> deviceExtensions;
  std::vector<const char*> instancePointers;
  std::vector<const char*> devicePointers;
  VulkanQueueLockCallbacks callbacks;
  VulkanEnabledFeatureSnapshot enabledFeatures;
};
} // namespace

std::unique_ptr<VulkanDecodeBridge> VulkanDecodeBridge::Create(const VulkanDecodeBackend& backend,
                                                               VulkanQueueLockCallbacks callbacks,
                                                               std::string& error)
{
  error.clear();
  if (backend.instance == VK_NULL_HANDLE || backend.physicalDevice == VK_NULL_HANDLE ||
      backend.device == VK_NULL_HANDLE || backend.getInstanceProcAddr == nullptr)
  {
    error = "canonical Vulkan backend handles or proc-address function are missing";
    return {};
  }
  if (backend.apiVersion < VK_API_VERSION_1_3)
  {
    error = "FFmpeg Vulkan hardware context requires Vulkan API 1.3 or newer";
    return {};
  }
  if (backend.enabledFeatures.features.pNext && !backend.enabledFeatures.pNextOwner)
  {
    error = "Vulkan feature pNext chain requires an owning lifetime token";
    return {};
  }
  const auto queueLockMode = GetQueueLockMode(callbacks);
  if (queueLockMode == VulkanQueueLockMode::InvalidPair)
  {
    error = "Vulkan queue lock and unlock callbacks must be supplied as a pair";
    return {};
  }
  if (queueLockMode == VulkanQueueLockMode::DriverInternallySynchronized &&
      !HasDriverQueueSynchronization(backend))
  {
    error = "FFmpeg internal queue locking is unavailable without the enabled Vulkan "
            "internally-synchronized-queues feature";
    return {};
  }
  if (backend.queueFamilies.empty() || backend.queueFamilies.size() > 64)
  {
    error = "FFmpeg Vulkan context requires between 1 and 64 queue families";
    return {};
  }
  auto bridge = std::unique_ptr<VulkanDecodeBridge>(new VulkanDecodeBridge());
  bridge->m_deviceRef = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_VULKAN);
  if (!bridge->m_deviceRef)
  {
    error = "FFmpeg failed to allocate Vulkan hardware-device context";
    return {};
  }
  auto* deviceContext = reinterpret_cast<AVHWDeviceContext*>(bridge->m_deviceRef->data);
  auto* state = new DeviceContextState();
  state->callbacks = callbacks;
  state->enabledFeatures = backend.enabledFeatures;
  state->instanceExtensions = backend.enabledInstanceExtensions;
  state->deviceExtensions = backend.enabledDeviceExtensions;
  for (const auto& ext : state->instanceExtensions)
    state->instancePointers.push_back(ext.c_str());
  for (const auto& ext : state->deviceExtensions)
    state->devicePointers.push_back(ext.c_str());
  deviceContext->user_opaque = state;
  deviceContext->free = FreeDeviceContext;
  auto* vkContext = static_cast<AVVulkanDeviceContext*>(deviceContext->hwctx);
  vkContext->inst = backend.instance;
  vkContext->get_proc_addr = backend.getInstanceProcAddr;
  vkContext->phys_dev = backend.physicalDevice;
  vkContext->act_dev = backend.device;
  vkContext->device_features = state->enabledFeatures.features;
  vkContext->enabled_inst_extensions =
      state->instancePointers.empty() ? nullptr : state->instancePointers.data();
  vkContext->nb_enabled_inst_extensions = static_cast<int>(state->instancePointers.size());
  vkContext->enabled_dev_extensions =
      state->devicePointers.empty() ? nullptr : state->devicePointers.data();
  vkContext->nb_enabled_dev_extensions = static_cast<int>(state->devicePointers.size());
  const auto queueFamilies = DescribeQueueFamilies(backend);
  vkContext->nb_qf = static_cast<int>(queueFamilies.size());
  std::copy(queueFamilies.begin(), queueFamilies.end(), vkContext->qf);
  if (!vkContext->nb_qf)
  {
    error = "canonical Vulkan backend has no queues available to FFmpeg";
    return {};
  }
#if FF_API_VULKAN_SYNC_QUEUES
  // FFmpeg 9.0.2 retains these callbacks as a deprecated compatibility path.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif
  vkContext->lock_queue =
      queueLockMode == VulkanQueueLockMode::InjectedAuthority ? LockQueue : nullptr;
  vkContext->unlock_queue =
      queueLockMode == VulkanQueueLockMode::InjectedAuthority ? UnlockQueue : nullptr;
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#endif
  if (av_hwdevice_ctx_init(bridge->m_deviceRef) < 0)
  {
    error = "FFmpeg failed to initialize the adopted Vulkan hardware-device context";
    return {};
  }
  return bridge;
}

VulkanDecodeBridge::~VulkanDecodeBridge()
{
  av_buffer_unref(&m_deviceRef);
}

AVBufferRef* VulkanDecodeBridge::AcquireDeviceRef() const noexcept
{
  return av_buffer_ref(m_deviceRef);
}

VulkanQueueLockMode VulkanDecodeBridge::GetQueueLockMode(
    VulkanQueueLockCallbacks callbacks) noexcept
{
  if (callbacks.lock && callbacks.unlock)
    return VulkanQueueLockMode::InjectedAuthority;
  if (!callbacks.lock && !callbacks.unlock)
    return VulkanQueueLockMode::DriverInternallySynchronized;
  return VulkanQueueLockMode::InvalidPair;
}

bool VulkanDecodeBridge::HasDriverQueueSynchronization(const VulkanDecodeBackend& backend) noexcept
{
  if (std::find(backend.enabledDeviceExtensions.begin(), backend.enabledDeviceExtensions.end(),
                VK_KHR_INTERNALLY_SYNCHRONIZED_QUEUES_EXTENSION_NAME) ==
      backend.enabledDeviceExtensions.end())
    return false;
  auto* base = static_cast<const VkBaseInStructure*>(backend.enabledFeatures.features.pNext);
  while (base)
  {
    if (base->sType ==
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INTERNALLY_SYNCHRONIZED_QUEUES_FEATURES_KHR)
    {
      const auto* feature =
          reinterpret_cast<const VkPhysicalDeviceInternallySynchronizedQueuesFeaturesKHR*>(base);
      return feature->internallySynchronizedQueues == VK_TRUE;
    }
    base = static_cast<const VkBaseInStructure*>(base->pNext);
  }
  return false;
}

std::vector<AVVulkanDeviceQueueFamily> VulkanDecodeBridge::DescribeQueueFamilies(
    const VulkanDecodeBackend& backend)
{
  std::vector<AVVulkanDeviceQueueFamily> result;
  result.reserve(backend.queueFamilies.size());
  for (const auto& family : backend.queueFamilies)
  {
    if (!family.createdQueueCount)
      continue;
    result.push_back({static_cast<int>(family.familyIndex),
                      static_cast<int>(family.createdQueueCount),
                      static_cast<VkQueueFlagBits>(family.queueFlags),
                      static_cast<VkVideoCodecOperationFlagBitsKHR>(family.videoCodecOperations)});
  }
  return result;
}

bool VulkanDecodeBridge::MapCodec(AVCodecID codec, VulkanVideoCodec& mapped) noexcept
{
  switch (codec)
  {
    case AV_CODEC_ID_H264:
      mapped = VulkanVideoCodec::H264;
      return true;
    case AV_CODEC_ID_HEVC:
      mapped = VulkanVideoCodec::HEVC;
      return true;
    case AV_CODEC_ID_AV1:
      mapped = VulkanVideoCodec::AV1;
      return true;
    case AV_CODEC_ID_VP9:
      mapped = VulkanVideoCodec::VP9;
      return true;
    default:
      mapped = VulkanVideoCodec::UNKNOWN;
      return false;
  }
}

void VulkanDecodeBridge::LockQueue(AVHWDeviceContext* context, uint32_t family, uint32_t index)
{
  auto* state = static_cast<DeviceContextState*>(context->user_opaque);
  if (state && state->callbacks.lock)
    state->callbacks.lock(state->callbacks.context, family, index);
}

void VulkanDecodeBridge::UnlockQueue(AVHWDeviceContext* context, uint32_t family, uint32_t index)
{
  auto* state = static_cast<DeviceContextState*>(context->user_opaque);
  if (state && state->callbacks.unlock)
    state->callbacks.unlock(state->callbacks.context, family, index);
}

void VulkanDecodeBridge::FreeDeviceContext(AVHWDeviceContext* context)
{
  delete static_cast<DeviceContextState*>(context->user_opaque);
  context->user_opaque = nullptr;
}
} // namespace KODI::RENDERING::VULKAN::DECODE
