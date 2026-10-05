#pragma once

#include "VulkanDecodeBackend.h"
#include "VulkanDecodeCapability.h"

extern "C"
{
#include <libavcodec/codec_id.h>
#include <libavutil/buffer.h>
#include <libavutil/hwcontext_vulkan.h>
}

#include <memory>
#include <string>
#include <vector>

struct AVHWDeviceContext;

namespace KODI::RENDERING::VULKAN::DECODE
{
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
  ~VulkanDecodeBridge();
  VulkanDecodeBridge(const VulkanDecodeBridge&) = delete;
  VulkanDecodeBridge& operator=(const VulkanDecodeBridge&) = delete;

  // Returns a new owning FFmpeg reference. Caller must av_buffer_unref it.
  [[nodiscard]] AVBufferRef* AcquireDeviceRef() const noexcept;
  [[nodiscard]] static bool MapCodec(AVCodecID codec, VulkanVideoCodec& mapped) noexcept;
  [[nodiscard]] static VulkanQueueLockMode GetQueueLockMode(
      VulkanQueueLockCallbacks callbacks) noexcept;
  [[nodiscard]] static bool HasDriverQueueSynchronization(
      const VulkanDecodeBackend& backend) noexcept;
  [[nodiscard]] static std::vector<AVVulkanDeviceQueueFamily> DescribeQueueFamilies(
      const VulkanDecodeBackend& backend);

private:
  VulkanDecodeBridge() = default;
  static void LockQueue(AVHWDeviceContext* context, uint32_t family, uint32_t index);
  static void UnlockQueue(AVHWDeviceContext* context, uint32_t family, uint32_t index);
  static void FreeDeviceContext(AVHWDeviceContext* context);

  AVBufferRef* m_deviceRef{};
};
} // namespace KODI::RENDERING::VULKAN::DECODE
