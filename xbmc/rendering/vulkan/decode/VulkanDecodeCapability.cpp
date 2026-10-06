#include "VulkanDecodeCapability.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN::DECODE
{
namespace
{
struct CodecInfo
{
  VulkanVideoCodec codec;
  VkVideoCodecOperationFlagBitsKHR operation;
  const char* extension;
};
constexpr CodecInfo CODECS[]{{VulkanVideoCodec::H264, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR,
                              VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME},
                             {VulkanVideoCodec::HEVC, VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR,
                              VK_KHR_VIDEO_DECODE_H265_EXTENSION_NAME},
                             {VulkanVideoCodec::AV1, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR,
                              VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME},
                             {VulkanVideoCodec::VP9, VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR,
                              VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME}};

bool HasExtension(const std::vector<std::string>& extensions, const char* name)
{
  return std::find(extensions.begin(), extensions.end(), name) != extensions.end();
}
} // namespace

VulkanDecodeCapability ResolveVulkanDecodeCapability(VulkanVideoCodec codec,
                                                     const VulkanDecodeBackend& backend) noexcept
{
  const auto info = std::find_if(std::begin(CODECS), std::end(CODECS),
                                 [codec](const CodecInfo& entry) { return entry.codec == codec; });
  if (info == std::end(CODECS))
    return {VulkanDecodeCapabilityStatus::UNSUPPORTED_CODEC, {}, nullptr};
  for (const char* extension : {VK_KHR_VIDEO_QUEUE_EXTENSION_NAME,
                                VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME, info->extension})
  {
    if (!HasExtension(backend.enabledDeviceExtensions, extension))
      return {VulkanDecodeCapabilityStatus::REQUIRED_EXTENSION_NOT_ENABLED, {}, extension};
  }

  bool hasDecodeQueue = false;
  std::optional<uint32_t> selectedQueue;
  for (const auto& family : backend.queueFamilies)
  {
    if (family.createdQueueCount == 0)
      continue;
    if ((family.queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) == 0)
      continue;
    hasDecodeQueue = true;
    if ((family.videoCodecOperations & info->operation) != 0)
      selectedQueue =
          selectedQueue ? std::min(*selectedQueue, family.familyIndex) : family.familyIndex;
  }
  if (selectedQueue)
    return {VulkanDecodeCapabilityStatus::SUPPORTED, selectedQueue, info->extension};
  if (!hasDecodeQueue)
    return {VulkanDecodeCapabilityStatus::NO_VIDEO_DECODE_QUEUE, {}, nullptr};
  return {VulkanDecodeCapabilityStatus::CODEC_OPERATION_UNSUPPORTED, {}, info->extension};
}

const char* VulkanVideoCodecName(VulkanVideoCodec codec) noexcept
{
  switch (codec)
  {
    case VulkanVideoCodec::H264:
      return "H.264";
    case VulkanVideoCodec::HEVC:
      return "HEVC";
    case VulkanVideoCodec::AV1:
      return "AV1";
    case VulkanVideoCodec::VP9:
      return "VP9";
    default:
      return "unknown";
  }
}

bool IsVulkanDecodeHwConfig(const AVCodecHWConfig* config) noexcept
{
  return config && config->device_type == AV_HWDEVICE_TYPE_VULKAN &&
         config->pix_fmt == AV_PIX_FMT_VULKAN &&
         (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) != 0;
}

bool HasVulkanDecodeHwConfig(const AVCodec* codec) noexcept
{
  if (!codec)
    return false;
  for (int index = 0; const AVCodecHWConfig* config = avcodec_get_hw_config(codec, index); ++index)
  {
    if (IsVulkanDecodeHwConfig(config))
      return true;
  }
  return false;
}

VulkanDecodeEligibility ResolveVulkanDecodeEligibility(VulkanVideoCodec codec,
                                                       bool hasVulkanHwConfig,
                                                       const VulkanDecodeBackend& backend) noexcept
{
  if (!hasVulkanHwConfig)
    return {VulkanDecodeEligibilityStatus::FFMPEG_VULKAN_HWCONFIG_MISSING, {}};
  auto capability = ResolveVulkanDecodeCapability(codec, backend);
  if (!capability.IsSupported())
    return {VulkanDecodeEligibilityStatus::BACKEND_CAPABILITY_UNAVAILABLE, capability};
  return {VulkanDecodeEligibilityStatus::ELIGIBLE, capability};
}

bool ShouldSelectVulkanFormat(const AVPixelFormat* formats, bool eligible) noexcept
{
  if (!eligible || !formats)
    return false;
  for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format)
  {
    if (*format == AV_PIX_FMT_VULKAN)
      return true;
  }
  return false;
}

bool ReleaseVulkanDeviceRefIfOwned(AVBufferRef** activeDeviceRef,
                                   const AVBufferRef* ownedDeviceRef) noexcept
{
  if (!activeDeviceRef || !*activeDeviceRef || !ownedDeviceRef ||
      (*activeDeviceRef)->buffer != ownedDeviceRef->buffer)
    return false;
  av_buffer_unref(activeDeviceRef);
  return true;
}

VulkanDecodedFrameAction ResolveVulkanDecodedFrameAction(bool vulkanWasSelected,
                                                         AVPixelFormat returnedFormat) noexcept
{
  if (returnedFormat == AV_PIX_FMT_VULKAN)
    return VulkanDecodedFrameAction::ACCEPT_VULKAN;
  return vulkanWasSelected ? VulkanDecodedFrameAction::REOPEN_WITH_FALLBACK
                           : VulkanDecodedFrameAction::ACCEPT_NON_VULKAN;
}
} // namespace KODI::RENDERING::VULKAN::DECODE
