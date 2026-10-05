#pragma once

#include "VulkanDecodeBackend.h"

#include <optional>

namespace KODI::RENDERING::VULKAN::DECODE
{
enum class VulkanVideoCodec
{
  H264,
  HEVC,
  AV1,
  VP9,
  UNKNOWN
};

enum class VulkanDecodeCapabilityStatus
{
  SUPPORTED,
  UNSUPPORTED_CODEC,
  REQUIRED_EXTENSION_NOT_ENABLED,
  NO_VIDEO_DECODE_QUEUE,
  CODEC_OPERATION_UNSUPPORTED
};

struct VulkanDecodeCapability
{
  VulkanDecodeCapabilityStatus status{VulkanDecodeCapabilityStatus::UNSUPPORTED_CODEC};
  std::optional<uint32_t> queueFamily;
  const char* missingExtension{};
  [[nodiscard]] bool IsSupported() const noexcept
  {
    return status == VulkanDecodeCapabilityStatus::SUPPORTED;
  }
};

[[nodiscard]] VulkanDecodeCapability ResolveVulkanDecodeCapability(
    VulkanVideoCodec codec, const VulkanDecodeBackend& backend) noexcept;
[[nodiscard]] const char* VulkanVideoCodecName(VulkanVideoCodec codec) noexcept;
} // namespace KODI::RENDERING::VULKAN::DECODE
