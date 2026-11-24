#pragma once

#include "VulkanDecodeBackend.h"

#include <optional>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavcodec/defs.h>
#include <libavutil/buffer.h>
#include <libavutil/pixfmt.h>
}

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

enum class VulkanDecodeEligibilityStatus
{
  ELIGIBLE,
  FFMPEG_VULKAN_HWCONFIG_MISSING,
  BACKEND_CAPABILITY_UNAVAILABLE,
};

enum class VulkanDecodedFrameAction
{
  ACCEPT_NON_VULKAN,
  ACCEPT_VULKAN,
  REOPEN_WITH_FALLBACK,
};

struct VulkanDecodeEligibility
{
  VulkanDecodeEligibilityStatus status{
      VulkanDecodeEligibilityStatus::BACKEND_CAPABILITY_UNAVAILABLE};
  VulkanDecodeCapability capability;
  [[nodiscard]] bool IsEligible() const noexcept
  {
    return status == VulkanDecodeEligibilityStatus::ELIGIBLE;
  }
};

//! Input facts needed to check one H.264 stream against Vulkan Video's H.264 profile API.
//! The software format describes the decoded stream layout; it is not a requested output path.
struct VulkanH264StreamRequirements
{
  int profile{AV_PROFILE_UNKNOWN};
  AVPixelFormat softwarePixelFormat{AV_PIX_FMT_NONE};
  int bitsPerRawSample{};
  uint32_t codedWidth{};
  uint32_t codedHeight{};
  bool interlaced{};
};

enum class VulkanH264ProfileStatus
{
  QUALIFIED,
  UNSUPPORTED_PROFILE,
  UNKNOWN_PROFILE,
  UNKNOWN_STREAM_FORMAT,
  UNKNOWN_STREAM_EXTENT,
  STREAM_FORMAT_UNSUPPORTED,
  PROFILE_QUERY_UNAVAILABLE,
  DEVICE_PROFILE_UNSUPPORTED,
  CODED_EXTENT_UNSUPPORTED,
  PROFILE_QUERY_FAILED,
};

struct VulkanH264ProfileCapability
{
  VulkanH264ProfileStatus status{VulkanH264ProfileStatus::UNKNOWN_PROFILE};
  int bitDepth{};
  VkVideoChromaSubsamplingFlagsKHR chromaSubsampling{};
  [[nodiscard]] bool IsQualified() const noexcept
  {
    return status == VulkanH264ProfileStatus::QUALIFIED;
  }
};

[[nodiscard]] VulkanDecodeCapability ResolveVulkanDecodeCapability(
    VulkanVideoCodec codec, const VulkanDecodeBackend& backend) noexcept;
[[nodiscard]] const char* VulkanVideoCodecName(VulkanVideoCodec codec) noexcept;
[[nodiscard]] bool IsVulkanDecodeHwConfig(const AVCodecHWConfig* config) noexcept;
[[nodiscard]] bool HasVulkanDecodeHwConfig(const AVCodec* codec) noexcept;
[[nodiscard]] VulkanDecodeEligibility ResolveVulkanDecodeEligibility(
    VulkanVideoCodec codec, bool hasVulkanHwConfig, const VulkanDecodeBackend& backend) noexcept;
[[nodiscard]] VulkanH264ProfileCapability ResolveVulkanH264ProfileCapability(
    const VulkanH264StreamRequirements& requirements, const VulkanDecodeBackend& backend) noexcept;
[[nodiscard]] const char* VulkanH264ProfileStatusName(VulkanH264ProfileStatus status) noexcept;
[[nodiscard]] bool ShouldSelectVulkanFormat(const AVPixelFormat* formats, bool eligible) noexcept;
[[nodiscard]] bool ReleaseVulkanDeviceRefIfOwned(AVBufferRef** activeDeviceRef,
                                                 const AVBufferRef* ownedDeviceRef) noexcept;
[[nodiscard]] VulkanDecodedFrameAction ResolveVulkanDecodedFrameAction(
    bool vulkanWasSelected, AVPixelFormat returnedFormat) noexcept;
} // namespace KODI::RENDERING::VULKAN::DECODE
