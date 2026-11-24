#include "rendering/vulkan/decode/VulkanDecodeBridge.h"
#include "rendering/vulkan/decode/VulkanDecodeCapability.h"
#include "rendering/vulkan/decode/VulkanDecodedPicture.h"
#include "rendering/vulkan/VulkanQueueAuthority.h"

extern "C"
{
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
#include <libavutil/pixfmt.h>
}

#include <algorithm>
#include <cstring>

#include <gtest/gtest.h>

using namespace KODI::RENDERING::VULKAN::DECODE;

namespace
{
int g_frameLockCount{};
int g_frameUnlockCount{};
VkResult g_videoCapabilityResult{VK_SUCCESS};
int g_videoCapabilityQueryCount{};
StdVideoH264ProfileIdc g_queriedH264Profile{STD_VIDEO_H264_PROFILE_IDC_INVALID};
VkVideoChromaSubsamplingFlagsKHR g_queriedChroma{};
VkVideoComponentBitDepthFlagsKHR g_queriedBitDepth{};
VkVideoDecodeH264PictureLayoutFlagBitsKHR g_queriedPictureLayout{};

void LockFrame(AVHWFramesContext*, AVVkFrame*)
{
  ++g_frameLockCount;
}

void UnlockFrame(AVHWFramesContext*, AVVkFrame*)
{
  ++g_frameUnlockCount;
}

void FreeFramesContext(void* opaque, uint8_t* data)
{
  auto* frames = reinterpret_cast<AVHWFramesContext*>(data);
  av_freep(&frames->hwctx);
  av_free(data);
}

AVFrame* MakeVulkanFrame(AVVkFrame*& vkFrameOut)
{
  AVFrame* frame = av_frame_alloc();
  if (!frame)
    return nullptr;
  auto* frames = static_cast<AVHWFramesContext*>(av_mallocz(sizeof(AVHWFramesContext)));
  if (!frames)
  {
    av_frame_free(&frame);
    return nullptr;
  }
  auto* vkFrames = static_cast<AVVulkanFramesContext*>(av_mallocz(sizeof(AVVulkanFramesContext)));
  if (!vkFrames)
  {
    av_free(frames);
    av_frame_free(&frame);
    return nullptr;
  }
  frames->hwctx = vkFrames;
  frames->width = 1920;
  frames->height = 1088;
  vkFrames->format[0] = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
  vkFrames->lock_frame = LockFrame;
  vkFrames->unlock_frame = UnlockFrame;
  AVBufferRef* framesRef = av_buffer_create(reinterpret_cast<uint8_t*>(frames), sizeof(*frames),
                                            FreeFramesContext, nullptr, 0);
  if (!framesRef)
  {
    FreeFramesContext(nullptr, reinterpret_cast<uint8_t*>(frames));
    av_frame_free(&frame);
    return nullptr;
  }
  frame->hw_frames_ctx = framesRef;
  frame->buf[0] = av_buffer_allocz(sizeof(AVVkFrame));
  if (!frame->buf[0])
  {
    av_frame_free(&frame);
    return nullptr;
  }
  frame->format = AV_PIX_FMT_VULKAN;
  frame->width = 1918;
  frame->height = 1080;
  frame->data[0] = frame->buf[0]->data;
  vkFrameOut = reinterpret_cast<AVVkFrame*>(frame->data[0]);
  vkFrameOut->img[0] = reinterpret_cast<VkImage>(uintptr_t{1});
  vkFrameOut->sem[0] = reinterpret_cast<VkSemaphore>(uintptr_t{2});
  vkFrameOut->layout[0] = VK_IMAGE_LAYOUT_VIDEO_DECODE_DST_KHR;
  vkFrameOut->access[0] = VK_ACCESS_2_VIDEO_DECODE_WRITE_BIT_KHR;
  vkFrameOut->queue_family[0] = 4;
  vkFrameOut->sem_value[0] = 7;
  return frame;
}

VulkanDecodeBackend Backend()
{
  VulkanDecodeBackend backend;
  backend.enabledDeviceExtensions = {
      VK_KHR_VIDEO_QUEUE_EXTENSION_NAME,       VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME,
      VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME, VK_KHR_VIDEO_DECODE_H265_EXTENSION_NAME,
      VK_KHR_VIDEO_DECODE_AV1_EXTENSION_NAME,  VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME};
  return backend;
}

VulkanQueueFamilyDescriptor Family(uint32_t index, VkVideoCodecOperationFlagsKHR codecs)
{
  return {index, 8, 1, VK_QUEUE_VIDEO_DECODE_BIT_KHR, codecs, false};
}

VkResult VKAPI_CALL MockGetVideoCapabilities(VkPhysicalDevice,
                                             const VkVideoProfileInfoKHR* profile,
                                             VkVideoCapabilitiesKHR* capabilities)
{
  ++g_videoCapabilityQueryCount;
  g_queriedChroma = profile->chromaSubsampling;
  g_queriedBitDepth = profile->lumaBitDepth;
  const auto* h264 = static_cast<const VkVideoDecodeH264ProfileInfoKHR*>(profile->pNext);
  if (h264)
  {
    g_queriedH264Profile = h264->stdProfileIdc;
    g_queriedPictureLayout = h264->pictureLayout;
  }
  if (g_videoCapabilityResult == VK_SUCCESS)
  {
    capabilities->minCodedExtent = {16, 16};
    capabilities->maxCodedExtent = {4096, 2160};
  }
  return g_videoCapabilityResult;
}

PFN_vkVoidFunction VKAPI_CALL MockGetInstanceProcAddr(VkInstance, const char* name)
{
  if (std::strcmp(name, "vkGetPhysicalDeviceVideoCapabilitiesKHR") == 0)
    return reinterpret_cast<PFN_vkVoidFunction>(&MockGetVideoCapabilities);
  return nullptr;
}

VulkanDecodeBackend BackendWithVideoProfileQuery()
{
  auto backend = Backend();
  backend.instance = reinterpret_cast<VkInstance>(uintptr_t{1});
  backend.physicalDevice = reinterpret_cast<VkPhysicalDevice>(uintptr_t{2});
  backend.getInstanceProcAddr = MockGetInstanceProcAddr;
  return backend;
}
} // namespace

TEST(VulkanDecodeCapability, AllRequiredCodecsResolve)
{
  auto backend = Backend();
  backend.queueFamilies = {Family(2, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR),
                           Family(5, VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR),
                           Family(7, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR),
                           Family(9, VK_VIDEO_CODEC_OPERATION_DECODE_VP9_BIT_KHR)};
  EXPECT_TRUE(ResolveVulkanDecodeCapability(VulkanVideoCodec::H264, backend).IsSupported());
  EXPECT_TRUE(ResolveVulkanDecodeCapability(VulkanVideoCodec::HEVC, backend).IsSupported());
  EXPECT_TRUE(ResolveVulkanDecodeCapability(VulkanVideoCodec::AV1, backend).IsSupported());
  EXPECT_TRUE(ResolveVulkanDecodeCapability(VulkanVideoCodec::VP9, backend).IsSupported());
}

TEST(VulkanDecodeCapability, WrongOperationAndNoDecodeQueueAreDistinct)
{
  auto backend = Backend();
  backend.queueFamilies = {Family(3, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR)};
  EXPECT_EQ(ResolveVulkanDecodeCapability(VulkanVideoCodec::H264, backend).status,
            VulkanDecodeCapabilityStatus::CODEC_OPERATION_UNSUPPORTED);
  backend.queueFamilies = {{2, 8, 1, VK_QUEUE_GRAPHICS_BIT, 0, false}};
  EXPECT_EQ(ResolveVulkanDecodeCapability(VulkanVideoCodec::H264, backend).status,
            VulkanDecodeCapabilityStatus::NO_VIDEO_DECODE_QUEUE);
}

TEST(VulkanDecodeCapability, MissingExtensionAndUnknownCodec)
{
  auto backend = Backend();
  backend.enabledDeviceExtensions.erase(std::remove(backend.enabledDeviceExtensions.begin(),
                                                    backend.enabledDeviceExtensions.end(),
                                                    VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME),
                                        backend.enabledDeviceExtensions.end());
  const auto missingCodecExtension = ResolveVulkanDecodeCapability(VulkanVideoCodec::H264, backend);
  EXPECT_EQ(missingCodecExtension.status,
            VulkanDecodeCapabilityStatus::REQUIRED_EXTENSION_NOT_ENABLED);
  EXPECT_STREQ(missingCodecExtension.missingExtension, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME);
  backend.enabledDeviceExtensions.erase(std::remove(backend.enabledDeviceExtensions.begin(),
                                                    backend.enabledDeviceExtensions.end(),
                                                    VK_KHR_VIDEO_QUEUE_EXTENSION_NAME),
                                        backend.enabledDeviceExtensions.end());
  const auto missingVideoQueue = ResolveVulkanDecodeCapability(VulkanVideoCodec::AV1, backend);
  EXPECT_STREQ(missingVideoQueue.missingExtension, VK_KHR_VIDEO_QUEUE_EXTENSION_NAME);
  backend.enabledDeviceExtensions.push_back(VK_KHR_VIDEO_QUEUE_EXTENSION_NAME);
  backend.enabledDeviceExtensions.erase(std::remove(backend.enabledDeviceExtensions.begin(),
                                                    backend.enabledDeviceExtensions.end(),
                                                    VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME),
                                        backend.enabledDeviceExtensions.end());
  const auto missingDecodeQueue = ResolveVulkanDecodeCapability(VulkanVideoCodec::AV1, backend);
  EXPECT_STREQ(missingDecodeQueue.missingExtension, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME);
  EXPECT_EQ(ResolveVulkanDecodeCapability(VulkanVideoCodec::UNKNOWN, backend).status,
            VulkanDecodeCapabilityStatus::UNSUPPORTED_CODEC);
}

TEST(VulkanDecodeCapability, QueueCallbackPairingIsExplicit)
{
  VulkanQueueLockCallbacks none{};
  VulkanQueueLockCallbacks lockOnly{nullptr, +[](void*, uint32_t, uint32_t) {}, nullptr};
  VulkanQueueLockCallbacks unlockOnly{nullptr, nullptr, +[](void*, uint32_t, uint32_t) {}};
  VulkanQueueLockCallbacks both{nullptr, +[](void*, uint32_t, uint32_t) {},
                                +[](void*, uint32_t, uint32_t) {}};
  EXPECT_EQ(VulkanDecodeBridge::GetQueueLockMode(none),
            VulkanQueueLockMode::DriverInternallySynchronized);
  EXPECT_EQ(VulkanDecodeBridge::GetQueueLockMode(both), VulkanQueueLockMode::InjectedAuthority);
  EXPECT_EQ(VulkanDecodeBridge::GetQueueLockMode(lockOnly), VulkanQueueLockMode::InvalidPair);
  EXPECT_EQ(VulkanDecodeBridge::GetQueueLockMode(unlockOnly), VulkanQueueLockMode::InvalidPair);

  auto backend = Backend();
  backend.instance = reinterpret_cast<VkInstance>(1);
  backend.physicalDevice = reinterpret_cast<VkPhysicalDevice>(2);
  backend.device = reinterpret_cast<VkDevice>(3);
  backend.getInstanceProcAddr = vkGetInstanceProcAddr;
  backend.apiVersion = VK_API_VERSION_1_3;
  std::string error;
  EXPECT_FALSE(VulkanDecodeBridge::Create(backend, lockOnly, error));
  EXPECT_NE(error.find("must be supplied as a pair"), std::string::npos);

  EXPECT_FALSE(VulkanDecodeBridge::HasDriverQueueSynchronization(backend));
  EXPECT_FALSE(VulkanDecodeBridge::Create(backend, none, error));
  EXPECT_NE(error.find("internally-synchronized-queues feature"), std::string::npos);
  backend.enabledDeviceExtensions.push_back(VK_KHR_INTERNALLY_SYNCHRONIZED_QUEUES_EXTENSION_NAME);
  auto syncFeature = std::make_shared<VkPhysicalDeviceInternallySynchronizedQueuesFeaturesKHR>();
  syncFeature->sType =
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INTERNALLY_SYNCHRONIZED_QUEUES_FEATURES_KHR;
  syncFeature->internallySynchronizedQueues = VK_TRUE;
  backend.enabledFeatures.features.pNext = syncFeature.get();
  backend.enabledFeatures.pNextOwner = syncFeature;
  EXPECT_TRUE(VulkanDecodeBridge::HasDriverQueueSynchronization(backend));
}

TEST(VulkanDecodeCapability, QueueDescriptionUsesCreatedCount)
{
  auto backend = Backend();
  backend.queueFamilies = {Family(6, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR)};
  backend.queueFamilies[0].queueCount = 16;
  backend.queueFamilies[0].createdQueueCount = 1;
  const auto described = VulkanDecodeBridge::DescribeQueueFamilies(backend);
  ASSERT_EQ(described.size(), 1u);
  EXPECT_EQ(described[0].num, 1);
  EXPECT_EQ(described[0].idx, 6);
}

TEST(VulkanDecodeCapability, FFmpegQueueDescriptionExcludesCapableButUncreatedFamily)
{
  auto backend = Backend();
  backend.queueFamilies = {{2, 8, 0, VK_QUEUE_VIDEO_DECODE_BIT_KHR,
                            VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false, true},
                           {5, 4, 1, VK_QUEUE_VIDEO_DECODE_BIT_KHR,
                            VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false, true}};
  const auto described = VulkanDecodeBridge::DescribeQueueFamilies(backend);
  ASSERT_EQ(described.size(), 1u);
  EXPECT_EQ(described[0].idx, 5);
  EXPECT_EQ(described[0].num, 1);
  EXPECT_TRUE((described[0].flags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) != 0);
  EXPECT_EQ(described[0].video_caps, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR);
}

TEST(VulkanDecodeCapability, SparsePhysicalInventoryUsesCreatedProjectionForQualification)
{
  auto backend = Backend();
  backend.queueFamilies = {
      {0, 8, 0, VK_QUEUE_VIDEO_DECODE_BIT_KHR,
       VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false, true},
      {1, 4, 1, VK_QUEUE_GRAPHICS_BIT, 0, true, true},
      {2, 2, 1, VK_QUEUE_VIDEO_DECODE_BIT_KHR,
       VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false, true}};

  const auto described = VulkanDecodeBridge::DescribeQueueFamilies(backend);
  ASSERT_EQ(described.size(), 2U);
  EXPECT_EQ(described[0].idx, 1);
  EXPECT_EQ(described[1].idx, 2);

  const std::vector<AVVulkanDeviceQueueFamily> ffmpegQueueFamilies{described[0], described[1]};
  EXPECT_TRUE(VulkanDecodeBridge::QueueFamilyDescriptionsMatch(described, ffmpegQueueFamilies));
  const std::vector<AVVulkanDeviceQueueFamily> positionalPhysicalPrefix{
      {0, 0, VK_QUEUE_VIDEO_DECODE_BIT_KHR,
       VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR},
      {1, 1, VK_QUEUE_GRAPHICS_BIT,
       static_cast<VkVideoCodecOperationFlagBitsKHR>(0)}};
  EXPECT_FALSE(
      VulkanDecodeBridge::QueueFamilyDescriptionsMatch(described, positionalPhysicalPrefix));

  const auto callbackCoordinate = VulkanDecodeBridge::FirstCreatedQueueCoordinate(described);
  ASSERT_TRUE(callbackCoordinate);
  EXPECT_EQ(callbackCoordinate->first, 1U);
  EXPECT_EQ(callbackCoordinate->second, 0U);
  const auto selected = std::find_if(backend.queueFamilies.begin(), backend.queueFamilies.end(),
                                     [&](const auto& family) {
                                       return family.familyIndex == callbackCoordinate->first;
                                     });
  ASSERT_NE(selected, backend.queueFamilies.end());
  EXPECT_GT(selected->createdQueueCount, callbackCoordinate->second);
  EXPECT_NE(callbackCoordinate->first, 0U);

  KODI::RENDERING::VULKAN::VulkanQueueAuthority authority(
      {KODI::RENDERING::GraphicsBackendType::VULKAN,
       KODI::RENDERING::GraphicsPhysicalDeviceIdentity{9}, 1},
      {{{callbackCoordinate->first, callbackCoordinate->second},
        reinterpret_cast<VkQueue>(uintptr_t{1})}});
  EXPECT_TRUE(authority.Acquire({callbackCoordinate->first, callbackCoordinate->second}));
  EXPECT_FALSE(authority.Acquire({0, 0}));
}

TEST(VulkanDecodeCapability, FeatureChainOwnerIsRetainedBySnapshotCopies)
{
  struct FeatureChain
  {
    VkPhysicalDeviceVulkan12Features vulkan12{};
    FeatureChain() { vulkan12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES; }
  };
  auto owner = std::make_shared<FeatureChain>();
  std::weak_ptr<FeatureChain> weak = owner;
  VulkanEnabledFeatureSnapshot snapshot;
  snapshot.features.pNext = &owner->vulkan12;
  snapshot.pNextOwner = owner;
  VulkanEnabledFeatureSnapshot retained = snapshot;
  owner.reset();
  snapshot.pNextOwner.reset();
  EXPECT_FALSE(weak.expired());
  retained.pNextOwner.reset();
  EXPECT_TRUE(weak.expired());
}

TEST(VulkanDecodeCapability, CompatibleQueueSelectionIsDeterministic)
{
  auto backend = Backend();
  backend.queueFamilies = {Family(8, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR),
                           Family(2, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR)};
  const auto resolved = ResolveVulkanDecodeCapability(VulkanVideoCodec::H264, backend);
  ASSERT_TRUE(resolved.IsSupported());
  EXPECT_EQ(resolved.queueFamily, 2u);
}

TEST(VulkanDecodeCapability, AdvertisedQueuesAreNotUsableUntilCreated)
{
  auto backend = Backend();
  backend.queueFamilies = {{4, 16, 0, VK_QUEUE_VIDEO_DECODE_BIT_KHR,
                            VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR, false}};
  EXPECT_EQ(ResolveVulkanDecodeCapability(VulkanVideoCodec::H264, backend).status,
            VulkanDecodeCapabilityStatus::NO_VIDEO_DECODE_QUEUE);
}

TEST(VulkanDecodeCapability, FFmpegCodecMappingIsExplicit)
{
  VulkanVideoCodec mapped{};
  EXPECT_TRUE(VulkanDecodeBridge::MapCodec(AV_CODEC_ID_H264, mapped));
  EXPECT_EQ(mapped, VulkanVideoCodec::H264);
  EXPECT_TRUE(VulkanDecodeBridge::MapCodec(AV_CODEC_ID_HEVC, mapped));
  EXPECT_EQ(mapped, VulkanVideoCodec::HEVC);
  EXPECT_TRUE(VulkanDecodeBridge::MapCodec(AV_CODEC_ID_AV1, mapped));
  EXPECT_EQ(mapped, VulkanVideoCodec::AV1);
  EXPECT_TRUE(VulkanDecodeBridge::MapCodec(AV_CODEC_ID_VP9, mapped));
  EXPECT_EQ(mapped, VulkanVideoCodec::VP9);
  EXPECT_FALSE(VulkanDecodeBridge::MapCodec(AV_CODEC_ID_MPEG2VIDEO, mapped));
  EXPECT_EQ(mapped, VulkanVideoCodec::UNKNOWN);
}

TEST(VulkanDecodeCapability, RequiresCompatibleFFmpegVulkanHwConfig)
{
  AVCodecHWConfig config{};
  config.device_type = AV_HWDEVICE_TYPE_VULKAN;
  config.pix_fmt = AV_PIX_FMT_VULKAN;
  config.methods = AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX;
  EXPECT_TRUE(IsVulkanDecodeHwConfig(&config));

  config.device_type = AV_HWDEVICE_TYPE_VAAPI;
  EXPECT_FALSE(IsVulkanDecodeHwConfig(&config));
  config.device_type = AV_HWDEVICE_TYPE_VULKAN;
  config.pix_fmt = AV_PIX_FMT_NV12;
  EXPECT_FALSE(IsVulkanDecodeHwConfig(&config));
  config.pix_fmt = AV_PIX_FMT_VULKAN;
  config.methods = AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX;
  EXPECT_FALSE(IsVulkanDecodeHwConfig(&config));
  EXPECT_FALSE(IsVulkanDecodeHwConfig(nullptr));
}

TEST(VulkanDecodeCapability, EligibilityRequiresHwConfigAndCodecOperation)
{
  auto backend = Backend();
  backend.queueFamilies = {Family(3, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR)};
  EXPECT_EQ(ResolveVulkanDecodeEligibility(VulkanVideoCodec::H264, false, backend).status,
            VulkanDecodeEligibilityStatus::FFMPEG_VULKAN_HWCONFIG_MISSING);
  EXPECT_TRUE(ResolveVulkanDecodeEligibility(VulkanVideoCodec::H264, true, backend).IsEligible());
  EXPECT_EQ(ResolveVulkanDecodeEligibility(VulkanVideoCodec::HEVC, true, backend).status,
            VulkanDecodeEligibilityStatus::BACKEND_CAPABILITY_UNAVAILABLE);
}

TEST(VulkanDecodeCapability, H264HighProfileQueriesActualProfileDepthChromaAndExtent)
{
  g_videoCapabilityResult = VK_SUCCESS;
  g_videoCapabilityQueryCount = 0;
  VulkanH264StreamRequirements requirements{
      AV_PROFILE_H264_HIGH, AV_PIX_FMT_YUV420P, 8, 1920, 1080, false};
  const auto result =
      ResolveVulkanH264ProfileCapability(requirements, BackendWithVideoProfileQuery());
  EXPECT_TRUE(result.IsQualified());
  EXPECT_EQ(result.bitDepth, 8);
  EXPECT_EQ(result.chromaSubsampling, VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR);
  EXPECT_EQ(g_videoCapabilityQueryCount, 1);
  EXPECT_EQ(g_queriedH264Profile, STD_VIDEO_H264_PROFILE_IDC_HIGH);
  EXPECT_EQ(g_queriedChroma, VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR);
  EXPECT_EQ(g_queriedBitDepth, VK_VIDEO_COMPONENT_BIT_DEPTH_8_BIT_KHR);
  EXPECT_EQ(g_queriedPictureLayout, VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_PROGRESSIVE_KHR);
}

TEST(VulkanDecodeCapability, H264HighTenIsRejectedBeforeDeviceProfileQuery)
{
  g_videoCapabilityQueryCount = 0;
  VulkanH264StreamRequirements requirements{
      AV_PROFILE_H264_HIGH_10, AV_PIX_FMT_YUV420P10LE, 10, 1920, 1080, false};
  const auto result =
      ResolveVulkanH264ProfileCapability(requirements, BackendWithVideoProfileQuery());
  EXPECT_EQ(result.status, VulkanH264ProfileStatus::UNSUPPORTED_PROFILE);
  EXPECT_FALSE(result.IsQualified());
  EXPECT_EQ(g_videoCapabilityQueryCount, 0);
}

TEST(VulkanDecodeCapability, DeviceCanRejectProfileDepthAndChromaCombination)
{
  g_videoCapabilityResult = VK_ERROR_VIDEO_PROFILE_OPERATION_NOT_SUPPORTED_KHR;
  g_videoCapabilityQueryCount = 0;
  VulkanH264StreamRequirements requirements{
      AV_PROFILE_H264_HIGH, AV_PIX_FMT_YUV420P10LE, 10, 1280, 720, true};
  const auto result =
      ResolveVulkanH264ProfileCapability(requirements, BackendWithVideoProfileQuery());
  EXPECT_EQ(result.status, VulkanH264ProfileStatus::DEVICE_PROFILE_UNSUPPORTED);
  EXPECT_EQ(g_videoCapabilityQueryCount, 1);
  EXPECT_EQ(g_queriedBitDepth, VK_VIDEO_COMPONENT_BIT_DEPTH_10_BIT_KHR);
  EXPECT_EQ(g_queriedChroma, VK_VIDEO_CHROMA_SUBSAMPLING_420_BIT_KHR);
  EXPECT_EQ(g_queriedPictureLayout,
            VK_VIDEO_DECODE_H264_PICTURE_LAYOUT_INTERLACED_INTERLEAVED_LINES_BIT_KHR);
  g_videoCapabilityResult = VK_SUCCESS;
}

TEST(VulkanDecodeCapability, H264ProfileQualificationFailsClosedForUnknownOrInvalidFacts)
{
  auto backend = BackendWithVideoProfileQuery();
  VulkanH264StreamRequirements requirements{
      AV_PROFILE_UNKNOWN, AV_PIX_FMT_YUV420P, 8, 1920, 1080, false};
  EXPECT_EQ(ResolveVulkanH264ProfileCapability(requirements, backend).status,
            VulkanH264ProfileStatus::UNKNOWN_PROFILE);

  requirements.profile = AV_PROFILE_H264_HIGH;
  requirements.softwarePixelFormat = AV_PIX_FMT_NONE;
  EXPECT_EQ(ResolveVulkanH264ProfileCapability(requirements, backend).status,
            VulkanH264ProfileStatus::UNKNOWN_STREAM_FORMAT);

  requirements.softwarePixelFormat = AV_PIX_FMT_YUV420P;
  requirements.bitsPerRawSample = 10;
  EXPECT_EQ(ResolveVulkanH264ProfileCapability(requirements, backend).status,
            VulkanH264ProfileStatus::STREAM_FORMAT_UNSUPPORTED);

  requirements.bitsPerRawSample = 8;
  requirements.codedWidth = 0;
  EXPECT_EQ(ResolveVulkanH264ProfileCapability(requirements, backend).status,
            VulkanH264ProfileStatus::UNKNOWN_STREAM_EXTENT);

  requirements.codedWidth = 5000;
  const auto extent = ResolveVulkanH264ProfileCapability(requirements, backend);
  EXPECT_EQ(extent.status, VulkanH264ProfileStatus::CODED_EXTENT_UNSUPPORTED);
}

TEST(VulkanDecodeCapability, VulkanFormatSelectionIsExplicitAndPreservesFallbackCandidates)
{
  const AVPixelFormat formats[]{AV_PIX_FMT_VAAPI, AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P,
                                AV_PIX_FMT_NONE};
  EXPECT_TRUE(ShouldSelectVulkanFormat(formats, true));
  EXPECT_FALSE(ShouldSelectVulkanFormat(formats, false));
  const AVPixelFormat fallbackFormats[]{AV_PIX_FMT_VAAPI, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  EXPECT_FALSE(ShouldSelectVulkanFormat(fallbackFormats, true));
  EXPECT_FALSE(ShouldSelectVulkanFormat(nullptr, true));
}

TEST(VulkanDecodeCapability, EarlierHardwareCandidateCanRetireOnlyTheVD3DeviceRef)
{
  const AVPixelFormat candidates[]{AV_PIX_FMT_VAAPI, AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P,
                                   AV_PIX_FMT_NONE};
  AVBufferRef* vd3OwnedRef = av_buffer_alloc(8);
  ASSERT_NE(vd3OwnedRef, nullptr);
  AVBufferRef* codecDeviceRef = av_buffer_ref(vd3OwnedRef);
  ASSERT_NE(codecDeviceRef, nullptr);

  // Model Kodi successfully opening the earlier VAAPI candidate.
  const AVPixelFormat selected = candidates[0];
  ASSERT_EQ(selected, AV_PIX_FMT_VAAPI);
  EXPECT_TRUE(ReleaseVulkanDeviceRefIfOwned(&codecDeviceRef, vd3OwnedRef));
  EXPECT_EQ(codecDeviceRef, nullptr);
  EXPECT_NE(vd3OwnedRef, nullptr);
  EXPECT_FALSE(ShouldSelectVulkanFormat(candidates, false));

  av_buffer_unref(&vd3OwnedRef);
}

TEST(VulkanDecodeCapability, ReplacementHardwareDeviceSurvivesVD3Cleanup)
{
  AVBufferRef* vd3OwnedRef = av_buffer_alloc(8);
  AVBufferRef* replacementOwner = av_buffer_alloc(8);
  ASSERT_NE(vd3OwnedRef, nullptr);
  ASSERT_NE(replacementOwner, nullptr);
  AVBufferRef* activeCodecRef = av_buffer_ref(replacementOwner);
  ASSERT_NE(activeCodecRef, nullptr);
  AVBuffer* replacementBuffer = activeCodecRef->buffer;

  EXPECT_FALSE(ReleaseVulkanDeviceRefIfOwned(&activeCodecRef, vd3OwnedRef));
  ASSERT_NE(activeCodecRef, nullptr);
  EXPECT_EQ(activeCodecRef->buffer, replacementBuffer);

  av_buffer_unref(&activeCodecRef);
  av_buffer_unref(&replacementOwner);
  av_buffer_unref(&vd3OwnedRef);
}

TEST(VulkanDecodeCapability, VulkanContractRejectsNonVulkanReturnedFrame)
{
  EXPECT_EQ(ResolveVulkanDecodedFrameAction(true, AV_PIX_FMT_NV12),
            VulkanDecodedFrameAction::REOPEN_WITH_FALLBACK);
  EXPECT_EQ(ResolveVulkanDecodedFrameAction(false, AV_PIX_FMT_NV12),
            VulkanDecodedFrameAction::ACCEPT_NON_VULKAN);
  EXPECT_EQ(ResolveVulkanDecodedFrameAction(true, AV_PIX_FMT_VULKAN),
            VulkanDecodedFrameAction::ACCEPT_VULKAN);
}

TEST(VulkanDecodeCapability, IneligibleVulkanCandidateKeepsSoftwareFallbackAvailable)
{
  const AVPixelFormat candidates[]{AV_PIX_FMT_VULKAN, AV_PIX_FMT_YUV420P, AV_PIX_FMT_NONE};
  EXPECT_FALSE(ShouldSelectVulkanFormat(candidates, false));
  EXPECT_EQ(candidates[1], AV_PIX_FMT_YUV420P);
  AVBufferRef* vd3OwnedRef = av_buffer_alloc(8);
  ASSERT_NE(vd3OwnedRef, nullptr);
  AVBufferRef* activeCodecRef = av_buffer_ref(vd3OwnedRef);
  ASSERT_NE(activeCodecRef, nullptr);
  EXPECT_TRUE(ReleaseVulkanDeviceRefIfOwned(&activeCodecRef, vd3OwnedRef));
  EXPECT_EQ(activeCodecRef, nullptr);
  av_buffer_unref(&vd3OwnedRef);
}

TEST(VulkanDecodeCapability, NonVulkanFrameIsRejected)
{
  AVFrame* frame = av_frame_alloc();
  ASSERT_NE(frame, nullptr);
  frame->format = AV_PIX_FMT_NV12;
  const char* failureReason = nullptr;
  EXPECT_FALSE(VulkanDecodedPicture::Retain(frame, &failureReason));
  ASSERT_NE(failureReason, nullptr);
  EXPECT_STREQ(failureReason, "frame_format_not_vulkan");
  av_frame_free(&frame);
}

TEST(VulkanDecodeCapability, RetainsFrameAndLocksLiveSubmissionState)
{
  g_frameLockCount = 0;
  g_frameUnlockCount = 0;
  AVVkFrame* rawVkFrame{};
  AVFrame* source = MakeVulkanFrame(rawVkFrame);
  ASSERT_NE(source, nullptr);
  auto picture = VulkanDecodedPicture::Retain(source);
  ASSERT_NE(picture, nullptr);
  av_frame_free(&source);

  EXPECT_EQ(picture->VisibleWidth(), 1918);
  EXPECT_EQ(picture->VisibleHeight(), 1080);
  EXPECT_EQ(picture->CodedWidth(), 1920);
  EXPECT_EQ(picture->CodedHeight(), 1088);
  ASSERT_EQ(picture->Images().size(), 1u);
  EXPECT_EQ(picture->Images()[0].image, reinterpret_cast<VkImage>(uintptr_t{1}));
  EXPECT_EQ(picture->Images()[0].timelineSemaphore, reinterpret_cast<VkSemaphore>(uintptr_t{2}));

  auto submission = picture->AcquireSubmissionState();
  ASSERT_NE(submission, nullptr);
  ASSERT_EQ(submission->States().size(), 1u);
  EXPECT_EQ(submission->States()[0].timelineValue, 7u);
  submission->States()[0].layout = VK_IMAGE_LAYOUT_GENERAL;
  submission->States()[0].access = VK_ACCESS_2_SHADER_READ_BIT;
  submission->States()[0].queueFamily = VK_QUEUE_FAMILY_IGNORED;
  submission->States()[0].timelineValue = 8;
  EXPECT_EQ(g_frameLockCount, 1);
  EXPECT_EQ(g_frameUnlockCount, 0);
  submission->Commit();
  EXPECT_EQ(g_frameUnlockCount, 1);
  EXPECT_EQ(rawVkFrame->layout[0], VK_IMAGE_LAYOUT_GENERAL);
  EXPECT_EQ(rawVkFrame->sem_value[0], 8u);
}
