#include "VulkanDecodeBridge.h"

#include "VulkanDecodeCapability.h"
#include "rendering/vulkan/VulkanBackendLease.h"

extern "C"
{
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
}

#include "utils/log.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <utility>

namespace KODI::RENDERING::VULKAN::DECODE
{
namespace
{
VulkanDecodeBackend DescribeBackendInternal(const VulkanBackendLease& lease)
{
  VulkanDecodeBackend backend;
  backend.instance = lease.Instance();
  backend.physicalDevice = lease.PhysicalDevice();
  backend.device = lease.Device();
  backend.getInstanceProcAddr = vkGetInstanceProcAddr;
  backend.apiVersion = lease.ApiVersion();
  backend.enabledInstanceExtensions = lease.EnabledInstanceExtensions();
  backend.enabledDeviceExtensions = lease.EnabledDeviceExtensions();
  backend.enabledFeatures.features = lease.EnabledFeatures().features;
  const auto owner = lease.FoundationOwnerToken();
  backend.enabledFeatures.pNextOwner = std::shared_ptr<const void>(owner, &lease.EnabledFeatures());
  backend.lifetimeOwner = owner;
  for (const auto& family : lease.QueueFamilies())
  {
    VulkanQueueFamilyDescriptor decodeFamily;
    decodeFamily.familyIndex = family.familyIndex;
    decodeFamily.queueCount = family.physicalQueueCount;
    decodeFamily.createdQueueCount = family.createdQueueCount;
    decodeFamily.queueFlags = family.queueFlags;
    decodeFamily.videoCodecOperations = family.enabledVideoCodecOperations;
    decodeFamily.presentSupported = family.presentSupported;
    decodeFamily.videoCodecOperationsKnown = family.videoCodecOperationsKnown;
    backend.queueFamilies.emplace_back(decodeFamily);
  }
  return backend;
}

struct DeviceContextState
{
  std::vector<std::string> instanceExtensions;
  std::vector<std::string> deviceExtensions;
  std::vector<const char*> instancePointers;
  std::vector<const char*> devicePointers;
  VulkanQueueLockCallbacks callbacks;
  const VulkanQueueAuthority* canonicalAuthority{};
  bool collectQueueEvidence{};
  std::atomic<uint32_t> lockEntered{};
  std::atomic<uint32_t> lockAuthorityCalls{};
  std::atomic<uint32_t> lockReturned{};
  std::atomic<uint64_t> lockCoordinate{};
  std::atomic<uint32_t> unlockEntered{};
  std::atomic<uint32_t> unlockAuthorityCalls{};
  std::atomic<uint32_t> unlockReturned{};
  std::atomic<uint64_t> unlockCoordinate{};
  VulkanEnabledFeatureSnapshot enabledFeatures;
  std::shared_ptr<const void> lifetimeOwner;
};
} // namespace

VulkanDecodeBackend VulkanDecodeBridge::DescribeBackend(const VulkanBackendLease& lease)
{
  return DescribeBackendInternal(lease);
}

VulkanDecodeCapability VulkanDecodeBridge::ResolveCapability(
    VulkanVideoCodec codec, const VulkanBackendLease& lease)
{
  return ResolveVulkanDecodeCapability(codec, DescribeBackendInternal(lease));
}

std::unique_ptr<VulkanDecodeBridge> VulkanDecodeBridge::Create(const VulkanDecodeBackend& backend,
                                                               VulkanQueueLockCallbacks callbacks,
                                                               std::string& error)
{
  return CreateImpl(backend, callbacks, nullptr, false, error);
}

std::unique_ptr<VulkanDecodeBridge> VulkanDecodeBridge::CreateImpl(
    const VulkanDecodeBackend& backend,
    VulkanQueueLockCallbacks callbacks,
    const VulkanQueueAuthority* canonicalAuthority,
    bool collectQueueEvidence,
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
  state->canonicalAuthority = canonicalAuthority;
  state->collectQueueEvidence = collectQueueEvidence;
  state->enabledFeatures = backend.enabledFeatures;
  state->lifetimeOwner = backend.lifetimeOwner;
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

std::unique_ptr<VulkanDecodeBridge> VulkanDecodeBridge::Create(const VulkanBackendLease& lease,
                                                               std::string& error)
{
  if (lease.QueueAuthority().IsClosedForTerminalTeardown())
  {
    error = "canonical Vulkan queue callback authority is unavailable";
    return {};
  }
  auto backend = DescribeBackend(lease);
  VulkanQueueLockCallbacks callbacks{lease.QueueAuthority().CallbackContext(),
                                     VulkanQueueAuthority::LockCallback,
                                     VulkanQueueAuthority::UnlockCallback};
  return CreateImpl(backend, callbacks, &lease.QueueAuthority(), false, error);
}

VulkanLiveQualificationEvidence VulkanDecodeBridge::QualifyLiveLease(
    const VulkanBackendLease& lease)
{
  VulkanLiveQualificationEvidence evidence;
  if (!lease.IsValid())
  {
    evidence.status = VulkanLiveQualificationStatus::LEASE_UNAVAILABLE;
    evidence.diagnostic = "canonical Vulkan backend lease is unavailable";
    return evidence;
  }
  evidence.instance = lease.Instance();
  evidence.physicalDevice = lease.PhysicalDevice();
  evidence.device = lease.Device();
  evidence.foundationIdentity = lease.FoundationIdentity();
  evidence.apiVersion = lease.ApiVersion();
  evidence.enabledInstanceExtensionCount = lease.EnabledInstanceExtensions().size();
  evidence.enabledDeviceExtensionCount = lease.EnabledDeviceExtensions().size();
  auto backend = DescribeBackend(lease);
  evidence.queueFamilies = backend.queueFamilies;
  if (!evidence.instance || !evidence.physicalDevice || !evidence.device ||
      backend.enabledFeatures.features.sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 ||
      !backend.enabledFeatures.pNextOwner)
  {
    evidence.status = VulkanLiveQualificationStatus::FEATURE_SNAPSHOT_UNAVAILABLE;
    evidence.diagnostic = "canonical Vulkan feature snapshot or live handles are unavailable";
    return evidence;
  }
  if (backend.queueFamilies.empty())
  {
    evidence.status = VulkanLiveQualificationStatus::INVALID_QUEUE_FAMILY;
    evidence.diagnostic = "canonical Vulkan device has no created queues for FFmpeg";
    return evidence;
  }
  std::string error;
  const VulkanQueueLockCallbacks callbacks{lease.QueueAuthority().CallbackContext(),
                                           VulkanQueueAuthority::LockCallback,
                                           VulkanQueueAuthority::UnlockCallback};
  auto bridge = CreateImpl(backend, callbacks, &lease.QueueAuthority(), true, error);
  if (!bridge)
  {
    evidence.status = error.find("queue callback authority") != std::string::npos
                          ? VulkanLiveQualificationStatus::QUEUE_AUTHORITY_CALLBACK_FAILED
                      : error.find("allocate") != std::string::npos
                          ? VulkanLiveQualificationStatus::FFMPEG_CONTEXT_ALLOCATION_FAILED
                          : VulkanLiveQualificationStatus::FFMPEG_DEVICE_INITIALIZATION_FAILED;
    evidence.ffmpegContextAllocated = error.find("initialize") != std::string::npos;
    evidence.diagnostic = std::move(error);
    return evidence;
  }
  evidence.ffmpegContextAllocated = true;
  evidence.ffmpegInitialized = true;
  AVBufferRef* deviceRef = bridge->AcquireDeviceRef();
  if (!deviceRef)
  {
    evidence.status = VulkanLiveQualificationStatus::FFMPEG_CONTEXT_ALLOCATION_FAILED;
    evidence.diagnostic = "FFmpeg Vulkan device reference allocation failed";
    bridge.reset();
    evidence.bridgeTeardownComplete = true;
    return evidence;
  }
  evidence.acquiredDeviceRef = true;
  auto* deviceContext = reinterpret_cast<AVHWDeviceContext*>(deviceRef->data);
  auto* vkContext = static_cast<AVVulkanDeviceContext*>(deviceContext->hwctx);
  const auto describedQueueFamilies = DescribeQueueFamilies(backend);
  std::vector<AVVulkanDeviceQueueFamily> ffmpegQueueFamilies;
  const bool queueCountMatches =
      vkContext->nb_qf >= 0 &&
      static_cast<std::size_t>(vkContext->nb_qf) == describedQueueFamilies.size();
  for (int i = 0; i < vkContext->nb_qf; ++i)
  {
    ffmpegQueueFamilies.emplace_back(vkContext->qf[i]);
    VulkanQueueFamilyDescriptor family;
    family.familyIndex = static_cast<uint32_t>(vkContext->qf[i].idx);
    family.createdQueueCount = static_cast<uint32_t>(vkContext->qf[i].num);
    family.queueFlags = static_cast<VkQueueFlags>(vkContext->qf[i].flags);
    family.videoCodecOperations =
        static_cast<VkVideoCodecOperationFlagsKHR>(vkContext->qf[i].video_caps);
    family.videoCodecOperationsKnown = false;
    evidence.ffmpegQueueFamilies.emplace_back(family);
  }
  const bool queueContractMatches =
      queueCountMatches &&
      QueueFamilyDescriptionsMatch(describedQueueFamilies, ffmpegQueueFamilies);
  const auto callbackCoordinate = FirstCreatedQueueCoordinate(describedQueueFamilies);
#if FF_API_VULKAN_SYNC_QUEUES
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  if (queueContractMatches && callbackCoordinate && vkContext->lock_queue &&
      vkContext->unlock_queue)
  {
    bridge->ResetQueueCallbackEvidence();
    const bool expectedCallbacks =
        vkContext->lock_queue == LockQueue && vkContext->unlock_queue == UnlockQueue;
    vkContext->lock_queue(deviceContext, callbackCoordinate->first, callbackCoordinate->second);
    vkContext->unlock_queue(deviceContext, callbackCoordinate->first, callbackCoordinate->second);
    const auto route = bridge->QueueCallbackEvidence();
    evidence.callbackRoute = route;
    evidence.queueCallbacksRouted =
        expectedCallbacks && route.lockEntered == 1 && route.lockAuthorityCalls == 1 &&
        route.lockReturned == 1 && route.lockFamily == callbackCoordinate->first &&
        route.lockIndex == callbackCoordinate->second && route.unlockEntered == 1 &&
        route.unlockAuthorityCalls == 1 && route.unlockReturned == 1 &&
        route.unlockFamily == callbackCoordinate->first &&
        route.unlockIndex == callbackCoordinate->second;
  }
#pragma GCC diagnostic pop
#endif
  av_buffer_unref(&deviceRef);
  evidence.releasedDeviceRef = deviceRef == nullptr;
  bridge.reset();
  evidence.bridgeTeardownComplete = true;
  evidence.instancePreserved = lease.Instance() == evidence.instance;
  evidence.physicalDevicePreserved = lease.PhysicalDevice() == evidence.physicalDevice;
  evidence.devicePreserved = lease.Device() == evidence.device;
  evidence.foundationIdentityPreserved = lease.FoundationIdentity() == evidence.foundationIdentity;
  evidence.queueAuthorityOpen = !lease.QueueAuthority().IsClosedForTerminalTeardown();
  {
    auto queueLock = callbackCoordinate
                         ? lease.QueueAuthority().Acquire(
                               {callbackCoordinate->first, callbackCoordinate->second})
                         : std::nullopt;
    evidence.queueUsable = queueLock.has_value();
  }
  evidence.queueReleased = evidence.queueUsable;
  evidence.deviceSurvivedTeardown =
      evidence.instancePreserved && evidence.physicalDevicePreserved && evidence.devicePreserved &&
      evidence.foundationIdentityPreserved && evidence.queueAuthorityOpen && evidence.queueUsable &&
      evidence.queueReleased;
  if (!queueContractMatches || !evidence.queueCallbacksRouted)
  {
    evidence.status = VulkanLiveQualificationStatus::QUEUE_AUTHORITY_CALLBACK_FAILED;
    evidence.diagnostic = "FFmpeg queue-family contract or queue-authority callbacks failed";
  }
  else if (!evidence.deviceSurvivedTeardown)
  {
    evidence.status = VulkanLiveQualificationStatus::CANONICAL_DEVICE_CHANGED;
    evidence.diagnostic =
        "canonical Vulkan device or queue authority changed during bridge teardown";
  }
  else
  {
    evidence.status = VulkanLiveQualificationStatus::SUCCESS;
    evidence.diagnostic = "external Vulkan device adoption and teardown succeeded";
  }
  CLog::Log(evidence.status == VulkanLiveQualificationStatus::SUCCESS ? LOGINFO : LOGERROR,
            "VulkanDecode qualification status={} instance={:#x} physical={:#x} device={:#x} "
            "foundationGeneration={} api={} instanceExtensions={} deviceExtensions={} "
            "queueFamilies={} ffmpegContext={} ffmpegInit={} acquireRef={} releaseRef={} "
            "callbacks={} bridgeTeardown={} instanceAlive={} physicalAlive={} deviceAlive={} "
            "identityAlive={} authorityOpen={} queueUsable={} queueReleased={}",
            static_cast<int>(evidence.status), reinterpret_cast<uintptr_t>(evidence.instance),
            reinterpret_cast<uintptr_t>(evidence.physicalDevice),
            reinterpret_cast<uintptr_t>(evidence.device),
            evidence.foundationIdentity.contextGeneration, evidence.apiVersion,
            evidence.enabledInstanceExtensionCount, evidence.enabledDeviceExtensionCount,
            evidence.queueFamilies.size(), evidence.ffmpegContextAllocated,
            evidence.ffmpegInitialized, evidence.acquiredDeviceRef, evidence.releasedDeviceRef,
            evidence.queueCallbacksRouted, evidence.bridgeTeardownComplete,
            evidence.instancePreserved, evidence.physicalDevicePreserved, evidence.devicePreserved,
            evidence.foundationIdentityPreserved, evidence.queueAuthorityOpen, evidence.queueUsable,
            evidence.queueReleased);
  CLog::Log(
      LOGINFO,
      "VulkanDecode qualification lock entered={} authorityCalls={} returned={} "
      "family={} index={}; unlock entered={} authorityCalls={} returned={} family={} index={}",
      evidence.callbackRoute.lockEntered, evidence.callbackRoute.lockAuthorityCalls,
      evidence.callbackRoute.lockReturned, evidence.callbackRoute.lockFamily,
      evidence.callbackRoute.lockIndex, evidence.callbackRoute.unlockEntered,
      evidence.callbackRoute.unlockAuthorityCalls, evidence.callbackRoute.unlockReturned,
      evidence.callbackRoute.unlockFamily, evidence.callbackRoute.unlockIndex);
  for (const auto& family : evidence.queueFamilies)
    CLog::Log(LOGINFO,
              "VulkanDecode qualification Kodi family={} physical={} created={} flags={:#x} "
              "videoOperations=UNKNOWN",
              family.familyIndex, family.queueCount, family.createdQueueCount,
              static_cast<uint32_t>(family.queueFlags));
  for (const auto& family : evidence.ffmpegQueueFamilies)
    CLog::Log(LOGINFO, "VulkanDecode qualification FFmpeg queue family={} num={} flags={:#x}",
              family.familyIndex, family.createdQueueCount,
              static_cast<uint32_t>(family.queueFlags));
  return evidence;
}

VulkanQueueCallbackRouteEvidence VulkanDecodeBridge::QueueCallbackEvidence() const noexcept
{
  VulkanQueueCallbackRouteEvidence evidence;
  if (!m_deviceRef)
    return evidence;
  const auto* context = reinterpret_cast<const AVHWDeviceContext*>(m_deviceRef->data);
  const auto* state = static_cast<const DeviceContextState*>(context->user_opaque);
  if (!state)
    return evidence;
  const auto decodeCoordinate = [](uint64_t packed, uint32_t& family, uint32_t& index)
  {
    family = static_cast<uint32_t>(packed >> 32);
    index = static_cast<uint32_t>(packed);
  };
  evidence.lockEntered = state->lockEntered.load();
  evidence.lockAuthorityCalls = state->lockAuthorityCalls.load();
  evidence.lockReturned = state->lockReturned.load();
  decodeCoordinate(state->lockCoordinate.load(), evidence.lockFamily, evidence.lockIndex);
  evidence.unlockEntered = state->unlockEntered.load();
  evidence.unlockAuthorityCalls = state->unlockAuthorityCalls.load();
  evidence.unlockReturned = state->unlockReturned.load();
  decodeCoordinate(state->unlockCoordinate.load(), evidence.unlockFamily, evidence.unlockIndex);
  return evidence;
}

void VulkanDecodeBridge::ResetQueueCallbackEvidence() const noexcept
{
  if (!m_deviceRef)
    return;
  auto* context = reinterpret_cast<AVHWDeviceContext*>(m_deviceRef->data);
  auto* state = static_cast<DeviceContextState*>(context->user_opaque);
  if (!state)
    return;
  state->lockEntered = 0;
  state->lockAuthorityCalls = 0;
  state->lockReturned = 0;
  state->lockCoordinate = 0;
  state->unlockEntered = 0;
  state->unlockAuthorityCalls = 0;
  state->unlockReturned = 0;
  state->unlockCoordinate = 0;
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

bool VulkanDecodeBridge::QueueFamilyDescriptionsMatch(
    const std::vector<AVVulkanDeviceQueueFamily>& expected,
    const std::vector<AVVulkanDeviceQueueFamily>& actual) noexcept
{
  if (expected.size() != actual.size())
    return false;
  for (std::size_t i = 0; i < expected.size(); ++i)
  {
    if (expected[i].idx != actual[i].idx || expected[i].num != actual[i].num ||
        expected[i].flags != actual[i].flags || expected[i].video_caps != actual[i].video_caps)
      return false;
  }
  return true;
}

std::optional<std::pair<uint32_t, uint32_t>> VulkanDecodeBridge::FirstCreatedQueueCoordinate(
    const std::vector<AVVulkanDeviceQueueFamily>& described) noexcept
{
  for (const auto& family : described)
  {
    if (family.idx >= 0 && family.num > 0)
      return std::pair{static_cast<uint32_t>(family.idx), 0U};
  }
  return std::nullopt;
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
  if (!state || !state->callbacks.lock)
    return;
  const bool observe = state->collectQueueEvidence;
  const bool canonical = state->canonicalAuthority &&
                         state->callbacks.context == state->canonicalAuthority->CallbackContext() &&
                         state->callbacks.lock == VulkanQueueAuthority::LockCallback;
  if (observe)
  {
    state->lockEntered.fetch_add(1);
    state->lockCoordinate.store((static_cast<uint64_t>(family) << 32) | index);
    if (canonical)
      state->lockAuthorityCalls.fetch_add(1);
  }
  state->callbacks.lock(state->callbacks.context, family, index);
  if (observe && canonical)
    state->lockReturned.fetch_add(1);
}

void VulkanDecodeBridge::UnlockQueue(AVHWDeviceContext* context, uint32_t family, uint32_t index)
{
  auto* state = static_cast<DeviceContextState*>(context->user_opaque);
  if (!state || !state->callbacks.unlock)
    return;
  const bool observe = state->collectQueueEvidence;
  const bool canonical = state->canonicalAuthority &&
                         state->callbacks.context == state->canonicalAuthority->CallbackContext() &&
                         state->callbacks.unlock == VulkanQueueAuthority::UnlockCallback;
  if (observe)
  {
    state->unlockEntered.fetch_add(1);
    state->unlockCoordinate.store((static_cast<uint64_t>(family) << 32) | index);
    if (canonical)
      state->unlockAuthorityCalls.fetch_add(1);
  }
  state->callbacks.unlock(state->callbacks.context, family, index);
  if (observe && canonical)
    state->unlockReturned.fetch_add(1);
}

void VulkanDecodeBridge::FreeDeviceContext(AVHWDeviceContext* context)
{
  delete static_cast<DeviceContextState*>(context->user_opaque);
  context->user_opaque = nullptr;
}
} // namespace KODI::RENDERING::VULKAN::DECODE
