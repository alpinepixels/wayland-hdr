#pragma once

#include "VulkanDecodeBackend.h"
#include "VulkanDecodeCapability.h"
#include "rendering/GraphicsExecutionContext.h"

extern "C"
{
#include <libavcodec/codec_id.h>
#include <libavutil/buffer.h>
#include <libavutil/hwcontext_vulkan.h>
}

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct AVHWDeviceContext;

namespace KODI::RENDERING::VULKAN
{
class VulkanBackendLease;
class VulkanQueueAuthority;
}

namespace KODI::RENDERING::VULKAN::DECODE
{
enum class VulkanLiveQualificationStatus
{
  SUCCESS,
  LEASE_UNAVAILABLE,
  BACKEND_INVALID,
  FEATURE_SNAPSHOT_UNAVAILABLE,
  INVALID_QUEUE_FAMILY,
  FFMPEG_CONTEXT_ALLOCATION_FAILED,
  FFMPEG_DEVICE_INITIALIZATION_FAILED,
  QUEUE_AUTHORITY_CALLBACK_FAILED,
  CANONICAL_DEVICE_CHANGED,
};


struct VulkanQueueCallbackRouteEvidence
{
  uint32_t lockEntered{};
  uint32_t lockAuthorityCalls{};
  uint32_t lockReturned{};
  uint32_t lockFamily{};
  uint32_t lockIndex{};
  uint32_t unlockEntered{};
  uint32_t unlockAuthorityCalls{};
  uint32_t unlockReturned{};
  uint32_t unlockFamily{};
  uint32_t unlockIndex{};
};


struct VulkanLiveQualificationEvidence
{
  VulkanLiveQualificationStatus status{VulkanLiveQualificationStatus::LEASE_UNAVAILABLE};
  std::string diagnostic;
  VkInstance instance{VK_NULL_HANDLE};
  VkPhysicalDevice physicalDevice{VK_NULL_HANDLE};
  VkDevice device{VK_NULL_HANDLE};
  GraphicsExecutionContextIdentity foundationIdentity{};
  uint32_t apiVersion{};
  std::size_t enabledInstanceExtensionCount{};
  std::size_t enabledDeviceExtensionCount{};
  std::vector<VulkanQueueFamilyDescriptor> queueFamilies;
  std::vector<VulkanQueueFamilyDescriptor> ffmpegQueueFamilies;
  bool ffmpegContextAllocated{};
  bool ffmpegInitialized{};
  bool acquiredDeviceRef{};
  bool releasedDeviceRef{};
  VulkanQueueCallbackRouteEvidence callbackRoute;
  bool queueCallbacksRouted{};
  bool bridgeTeardownComplete{};
  bool instancePreserved{};
  bool physicalDevicePreserved{};
  bool devicePreserved{};
  bool foundationIdentityPreserved{};
  bool queueAuthorityOpen{};
  bool queueUsable{};
  bool queueReleased{};
  bool deviceSurvivedTeardown{};
};

struct VulkanQueueLockCallbacks
{
  void* context{};
  void (*lock)(void*, uint32_t family, uint32_t index){};
  void (*unlock)(void*, uint32_t family, uint32_t index){};
};

enum class VulkanQueueLockMode
{
  DriverInternallySynchronized,
  InjectedAuthority,
  InvalidPair
};

// Owns only FFmpeg's AVHWDeviceContext reference. The Vulkan handles remain
// externally owned. Callback context and extension strings must outlive it.
class VulkanDecodeBridge
{
public:
  static std::unique_ptr<VulkanDecodeBridge> Create(const VulkanDecodeBackend& backend,
                                                    VulkanQueueLockCallbacks callbacks,
                                                    std::string& error);
  static std::unique_ptr<VulkanDecodeBridge> Create(const VulkanBackendLease& lease,
                                                    std::string& error);
  // Explicit developer qualification only; never called from playback or startup.
  static VulkanLiveQualificationEvidence QualifyLiveLease(const VulkanBackendLease& lease);
  [[nodiscard]] VulkanQueueCallbackRouteEvidence QueueCallbackEvidence() const noexcept;
  ~VulkanDecodeBridge();
  VulkanDecodeBridge(const VulkanDecodeBridge&) = delete;
  VulkanDecodeBridge& operator=(const VulkanDecodeBridge&) = delete;

  // Returns a new owning FFmpeg reference. Caller must av_buffer_unref it.
  [[nodiscard]] AVBufferRef* AcquireDeviceRef() const noexcept;
  [[nodiscard]] static bool MapCodec(AVCodecID codec, VulkanVideoCodec& mapped) noexcept;
  [[nodiscard]] static VulkanQueueLockMode GetQueueLockMode(
      VulkanQueueLockCallbacks callbacks) noexcept;
  [[nodiscard]] static VulkanDecodeBackend DescribeBackend(const VulkanBackendLease& lease);
  [[nodiscard]] static VulkanDecodeCapability ResolveCapability(
      VulkanVideoCodec codec, const VulkanBackendLease& lease);
  [[nodiscard]] static bool HasDriverQueueSynchronization(
      const VulkanDecodeBackend& backend) noexcept;
  [[nodiscard]] static std::vector<AVVulkanDeviceQueueFamily> DescribeQueueFamilies(
      const VulkanDecodeBackend& backend);
  [[nodiscard]] static bool QueueFamilyDescriptionsMatch(
      const std::vector<AVVulkanDeviceQueueFamily>& expected,
      const std::vector<AVVulkanDeviceQueueFamily>& actual) noexcept;
  [[nodiscard]] static std::optional<std::pair<uint32_t, uint32_t>> FirstCreatedQueueCoordinate(
      const std::vector<AVVulkanDeviceQueueFamily>& described) noexcept;

private:
  VulkanDecodeBridge() = default;
  static std::unique_ptr<VulkanDecodeBridge> CreateImpl(
      const VulkanDecodeBackend& backend,
      VulkanQueueLockCallbacks callbacks,
      const VulkanQueueAuthority* canonicalAuthority,
      bool collectQueueEvidence,
      std::string& error);
  void ResetQueueCallbackEvidence() const noexcept;
  static void LockQueue(AVHWDeviceContext* context, uint32_t family, uint32_t index);
  static void UnlockQueue(AVHWDeviceContext* context, uint32_t family, uint32_t index);
  static void FreeDeviceContext(AVHWDeviceContext* context);

  AVBufferRef* m_deviceRef{};
};
} // namespace KODI::RENDERING::VULKAN::DECODE
