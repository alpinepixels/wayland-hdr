#include "VulkanDecodeCapability.h"

#include <algorithm>
#include <optional>

extern "C"
{
#include <libavutil/pixdesc.h>
}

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

struct H264ProfileMapping
{
  bool known{};
  bool representable{};
  StdVideoH264ProfileIdc profile{STD_VIDEO_H264_PROFILE_IDC_INVALID};
};

H264ProfileMapping MapH264Profile(int profile) noexcept
{
  switch (profile)
  {
    case AV_PROFILE_H264_BASELINE:
    case AV_PROFILE_H264_CONSTRAINED_BASELINE:
      return {true, true, STD_VIDEO_H264_PROFILE_IDC_BASELINE};
    case AV_PROFILE_H264_MAIN:
      return {true, true, STD_VIDEO_H264_PROFILE_IDC_MAIN};
    case AV_PROFILE_H264_HIGH:
      return {true, true, STD_VIDEO_H264_PROFILE_IDC_HIGH};
    case AV_PROFILE_H264_HIGH_444_PREDICTIVE:
      return {true, true, STD_VIDEO_H264_PROFILE_IDC_HIGH_444_PREDICTIVE};
    case AV_PROFILE_H264_HIGH_10:
    case AV_PROFILE_H264_HIGH_10_INTRA:
    case AV_PROFILE_H264_EXTENDED:
    case AV_PROFILE_H264_HIGH_422:
    case AV_PROFILE_H264_HIGH_422_INTRA:
    case AV_PROFILE_H264_STEREO_HIGH:
    case AV_PROFILE_H264_HIGH_444:
    case AV_PROFILE_H264_HIGH_444_INTRA:
    case AV_PROFILE_H264_CAVLC_444:
      // These FFmpeg profiles do not map to a Vulkan Video H.264 profile ID. In particular,
      // profile_idc 110 (High 10) is not representable by VkVideoDecodeH264ProfileInfoKHR.
      return {true, false, STD_VIDEO_H264_PROFILE_IDC_INVALID};
    default:
      return {false, false, STD_VIDEO_H264_PROFILE_IDC_INVALID};
  }
}

std::optional<VkVideoChromaSubsamplingFlagsKHR> GetChromaSubsampling(
    const AVPixFmtDescriptor& descriptor) noexcept
{
  if (descriptor.nb_components == 1)
    return VK_VIDEO_CHROMA_SUBSAMPLING_MONOCHROME_BIT_KHR;
  if (descriptor.log2_chroma_w == 1 && descriptor.log2_chroma_h == 1)
    return VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR;
  if (descriptor.log2_chroma_w == 1 && descriptor.log2_chroma_h == 0)
    return VK_VIDEO_CHROMA_SUBSAMPLING_422_BIT_KHR;
  if (descriptor.log2_chroma_w == 0 && descriptor.log2_chroma_h == 0)
    return VK_VIDEO_CHROMA_SUBSAMPLING_444_BIT_KHR;
  return std::nullopt;
}

std::optional<VkVideoComponentBitDepthFlagsKHR> GetBitDepth(int bitDepth) noexcept
{
  switch (bitDepth)
  {
    case 8:
      return VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR;
    case 10:
      return VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR;
    case 12:
      return VK_VIDEO_COMPONENT_BIT_DEPTH_12_BIT_KHR;
    default:
      return std::nullopt;
  }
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

VulkanH264ProfileCapability ResolveVulkanH264ProfileCapability(
    const VulkanH264StreamRequirements& requirements, const VulkanDecodeBackend& backend) noexcept
{
  const auto mapped = MapH264Profile(requirements.profile);
  if (!mapped.known)
    return {VulkanH264ProfileStatus::UNKNOWN_PROFILE};
  if (!mapped.representable)
    return {VulkanH264ProfileStatus::UNSUPPORTED_PROFILE};

  if (requirements.softwarePixelFormat == AV_PIX_FMT_NONE)
    return {VulkanH264ProfileStatus::UNKNOWN_STREAM_FORMAT};
  const AVPixFmtDescriptor* format = av_pix_fmt_desc_get(requirements.softwarePixelFormat);
  if (!format ||
      (format->flags & (AV_PIX_FMT_FLAG_HWACCEL | AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL)) != 0)
    return {VulkanH264ProfileStatus::UNKNOWN_STREAM_FORMAT};

  const int bitDepth =
      requirements.bitsPerRawSample > 0 ? requirements.bitsPerRawSample : format->comp[0].depth;
  if (bitDepth != format->comp[0].depth)
    return {VulkanH264ProfileStatus::STREAM_FORMAT_UNSUPPORTED, bitDepth};
  const auto vkBitDepth = GetBitDepth(bitDepth);
  const auto chroma = GetChromaSubsampling(*format);
  if (!vkBitDepth || !chroma)
    return {VulkanH264ProfileStatus::STREAM_FORMAT_UNSUPPORTED, bitDepth};
  if (requirements.codedWidth == 0 || requirements.codedHeight == 0)
    return {VulkanH264ProfileStatus::UNKNOWN_STREAM_EXTENT, bitDepth, *chroma};
  if (backend.instance == VK_NULL_HANDLE || backend.physicalDevice == VK_NULL_HANDLE ||
      !backend.getInstanceProcAddr)
    return {VulkanH264ProfileStatus::PROFILE_QUERY_UNAVAILABLE, bitDepth, *chroma};

  const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceVideoCapabilitiesKHR>(
      backend.getInstanceProcAddr(backend.instance, "vkGetPhysicalDeviceVideoCapabilitiesKHR"));
  if (!query)
    return {VulkanH264ProfileStatus::PROFILE_QUERY_UNAVAILABLE, bitDepth, *chroma};

  VkVideoDecodeH264ProfileInfoKHR h264Profile{};
  h264Profile.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR;
  h264Profile.stdProfileIdc = mapped.profile;
  h264Profile.pictureLayout =
      requirements.interlaced
          ? VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_INTERLACED_INTERLEAVED_LINES_BIT_KHR
          : VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR;
  VkVideoProfileInfoKHR profile{};
  profile.sType = VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR;
  profile.pNext = &h264Profile;
  profile.videoCodecOperation = VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR;
  profile.chromaSubsampling = *chroma;
  profile.lumaBitDepth = *vkBitDepth;
  profile.chromaBitDepth = *vkBitDepth;

  VkVideoDecodeH264CapabilitiesKHR h264Capabilities{};
  h264Capabilities.sType = VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_CAPABILITIES_KHR;
  VkVideoCapabilitiesKHR capabilities{};
  capabilities.sType = VK_STRUCTURE_TYPE_VIDEO_CAPABILITIES_KHR;
  capabilities.pNext = &h264Capabilities;
  const VkResult result = query(backend.physicalDevice, &profile, &capabilities);
  if (result == VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR ||
      result == VK_ERROR_VIDEO_PROFILE_FORMAT_NOT_SUPPORTED_KHR ||
      result == VK_ERROR_VIDEO_PROFILE_CODEC_NOT_SUPPORTED_KHR)
    return {VulkanH264ProfileStatus::DEVICE_PROFILE_UNSUPPORTED, bitDepth, *chroma};
  if (result != VK_SUCCESS)
    return {VulkanH264ProfileStatus::PROFILE_QUERY_FAILED, bitDepth, *chroma};

  if (requirements.codedWidth < capabilities.minCodedExtent.width ||
      requirements.codedHeight < capabilities.minCodedExtent.height ||
      requirements.codedWidth > capabilities.maxCodedExtent.width ||
      requirements.codedHeight > capabilities.maxCodedExtent.height)
    return {VulkanH264ProfileStatus::CODED_EXTENT_UNSUPPORTED, bitDepth, *chroma};

  return {VulkanH264ProfileStatus::QUALIFIED, bitDepth, *chroma};
}

const char* VulkanH264ProfileStatusName(VulkanH264ProfileStatus status) noexcept
{
  switch (status)
  {
    case VulkanH264ProfileStatus::QUALIFIED:
      return "QUALIFIED";
    case VulkanH264ProfileStatus::UNSUPPORTED_PROFILE:
      return "UNSUPPORTED_PROFILE";
    case VulkanH264ProfileStatus::UNKNOWN_PROFILE:
      return "UNKNOWN_PROFILE";
    case VulkanH264ProfileStatus::UNKNOWN_STREAM_FORMAT:
      return "UNKNOWN_STREAM_FORMAT";
    case VulkanH264ProfileStatus::UNKNOWN_STREAM_EXTENT:
      return "UNKNOWN_STREAM_EXTENT";
    case VulkanH264ProfileStatus::STREAM_FORMAT_UNSUPPORTED:
      return "STREAM_FORMAT_UNSUPPORTED";
    case VulkanH264ProfileStatus::PROFILE_QUERY_UNAVAILABLE:
      return "PROFILE_QUERY_UNAVAILABLE";
    case VulkanH264ProfileStatus::DEVICE_PROFILE_UNSUPPORTED:
      return "DEVICE_PROFILE_UNSUPPORTED";
    case VulkanH264ProfileStatus::CODED_EXTENT_UNSUPPORTED:
      return "CODED_EXTENT_UNSUPPORTED";
    case VulkanH264ProfileStatus::PROFILE_QUERY_FAILED:
      return "PROFILE_QUERY_FAILED";
  }
  return "UNKNOWN_STATUS";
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
