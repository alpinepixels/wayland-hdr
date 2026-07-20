/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGL.h"

#include <gtest/gtest.h>

namespace
{
class CTestLinuxRendererGL : public CLinuxRendererGL
{
public:
  struct MetadataSnapshot
  {
    AVColorPrimaries primaries;
    AVColorSpace colorSpace;
    AVColorTransferCharacteristic transfer;
    bool fullRange;
    int bits;
    bool hasDisplay;
    AVMasteringDisplayMetadata display;
    bool hasLight;
    AVContentLightMetadata light;
    bool hasDovi;
    float doviMaxPqY;
    std::vector<uint8_t> doviRpu;
    std::vector<uint8_t> doviBlob;
  };

  static MetadataSnapshot CopyMetadata(const VideoPicture& picture)
  {
    CPictureBuffer buffer;
    CopyFrameMetadata(buffer, picture);
    return {buffer.m_srcPrimaries,  buffer.m_srcColSpace,    buffer.m_srcColTransfer,
            buffer.m_srcFullRange,  buffer.m_srcBits,        buffer.hasDisplayMetadata,
            buffer.displayMetadata, buffer.hasLightMetadata, buffer.lightMetadata,
            buffer.hasDoviMetadata, buffer.doviMaxPqY,       buffer.doviRpuData,
            buffer.doviMetadataBlob};
  }
};

void PopulateHdrPicture(VideoPicture& picture, uint64_t sequence, int metadataSeed)
{
  picture.ResetFrameMetadata();
  picture.identity = {7, sequence, 11};
  picture.color_primaries = AVCOL_PRI_BT2020;
  picture.color_transfer = AVCOL_TRC_SMPTE2084;
  picture.color_space = AVCOL_SPC_BT2020_NCL;
  picture.color_range = 1;
  picture.chroma_position = AVCHROMA_LOC_TOPLEFT;
  picture.colorBits = 10;
  picture.iFlags = DVP_FLAG_INTERLACED | DVP_FLAG_TOP_FIELD_FIRST;
  picture.hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
  picture.hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;
  picture.strDVELType = "MEL";
  picture.hasDoviMetadata = true;
  picture.doviMaxPqY = 0.5f + static_cast<float>(metadataSeed) / 100.0f;
  picture.doviRpuData = {static_cast<uint8_t>(metadataSeed), 2, 3};
  picture.doviMetadataBlob = {static_cast<uint8_t>(metadataSeed), 5, 6};
  picture.hasDisplayMetadata = true;
  picture.displayMetadata.has_primaries = 1;
  picture.displayMetadata.display_primaries[0][0] = {metadataSeed, 100};
  picture.hasLightMetadata = true;
  picture.lightMetadata.MaxCLL = metadataSeed;
  picture.lightMetadata.MaxFALL = metadataSeed + 1;
}

KODI::VIDEO::VideoSourceLayout MakeSourceLayout(KODI::VIDEO::VideoSourceLayoutKind kind,
                                                uint32_t width,
                                                uint32_t height,
                                                AVPixelFormat pixelFormat,
                                                uint8_t planeCount,
                                                uint8_t sampleDepth,
                                                uint8_t storageDepth)
{
  KODI::VIDEO::VideoSourceLayout layout;
  layout.kind = kind;
  layout.decodedWidth = width;
  layout.decodedHeight = height;
  layout.visibleWidth = width;
  layout.visibleHeight = height;
  layout.codedWidth = width;
  layout.codedHeight = height;
  layout.pixelFormat = pixelFormat;
  layout.planeCount = planeCount;
  layout.sampleDepth = sampleDepth;
  layout.storageDepth = storageDepth;
  return layout;
}
} // namespace

TEST(TestVideoPicture, AssignDecodedPictureIdentity)
{
  VideoPictureIdentity identity;
  identity.timelineGeneration = 9;
  uint64_t sequence = 0;

  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.epoch, 3U);
  EXPECT_EQ(identity.sequence, 1U);
  EXPECT_EQ(identity.timelineGeneration, 9U);

  identity.sequence = 42;
  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.sequence, 2U);

  const VideoPictureIdentity current = identity;
  identity.epoch = 2;
  EXPECT_FALSE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(sequence, 2U);
  EXPECT_EQ(identity.epoch, 2U);

  identity = current;
  sequence = UINT64_MAX;
  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, sequence));
  EXPECT_EQ(identity.sequence, 1U);
}

TEST(TestVideoPicture, AssignDecodedPictureIdentityRequiresCurrentTimeline)
{
  VideoPictureIdentity identity;
  uint64_t sequence = 0;
  EXPECT_FALSE(AssignDecodedPictureIdentity(identity, 3, 0, sequence));
  EXPECT_FALSE(identity.IsValid());

  ASSERT_TRUE(AssignDecodedPictureIdentity(identity, 3, 9, sequence));
  EXPECT_EQ(identity.epoch, 3U);
  EXPECT_EQ(identity.sequence, 1U);
  EXPECT_EQ(identity.timelineGeneration, 9U);

  identity = {3, 0, 8};
  EXPECT_FALSE(AssignDecodedPictureIdentity(identity, 3, 9, sequence));
  EXPECT_EQ(sequence, 1U);
}

TEST(TestVideoPicture, ResetFrameMetadata)
{
  VideoPicture picture;
  picture.identity = {3, 7, 9};
  picture.sourcePacketSequence = 11;
  picture.hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
  picture.hdrTypeAlt = StreamHdrType::HDR_TYPE_HDR10PLUS;
  picture.strDVELType = "FEL";
  picture.hasDoviMetadata = true;
  picture.doviMaxPqY = 0.75f;
  picture.doviRpuData = {1, 2, 3};
  picture.doviMetadataBlob = {4, 5, 6};
  picture.hasDisplayMetadata = true;
  picture.hasLightMetadata = true;
  picture.pixelFormat = AV_PIX_FMT_YUV420P;
  picture.m_originalColorPrimaries = AVCOL_PRI_BT2020;
  picture.sourceColorState.classification =
      KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_5;

  picture.ResetFrameMetadata();

  EXPECT_FALSE(picture.identity.IsValid());
  EXPECT_EQ(picture.sourcePacketSequence, 0U);
  EXPECT_EQ(picture.hdrType, StreamHdrType::HDR_TYPE_NONE);
  EXPECT_EQ(picture.hdrTypeAlt, StreamHdrType::HDR_TYPE_NONE);
  EXPECT_TRUE(picture.strDVELType.empty());
  EXPECT_FALSE(picture.hasDoviMetadata);
  EXPECT_FLOAT_EQ(picture.doviMaxPqY, 0.0f);
  EXPECT_TRUE(picture.doviRpuData.empty());
  EXPECT_TRUE(picture.doviMetadataBlob.empty());
  EXPECT_FALSE(picture.hasDisplayMetadata);
  EXPECT_FALSE(picture.hasLightMetadata);
  EXPECT_EQ(picture.pixelFormat, AV_PIX_FMT_NONE);
  EXPECT_EQ(picture.m_originalColorPrimaries, AVCOL_PRI_UNSPECIFIED);
  EXPECT_EQ(picture.sourceColorState.classification,
            KODI::VIDEO::VideoSourceClassification::UNKNOWN);
}

TEST(TestVideoPicture, ConsecutiveCopyAndReusePreserveExactFrameMetadata)
{
  VideoPicture frameA;
  PopulateHdrPicture(frameA, 1, 1000);
  VideoPicture frameB;
  frameB.identity = {7, 2, 11};
  VideoPicture frameC;
  PopulateHdrPicture(frameC, 3, 4000);

  VideoPicture reused;
  reused.CopyRef(frameA);
  EXPECT_TRUE(reused.hasDoviMetadata);
  EXPECT_EQ(reused.lightMetadata.MaxCLL, 1000U);

  reused.ResetFrameMetadata();
  reused.CopyRef(frameB);
  EXPECT_EQ(reused.identity.sequence, 2U);
  EXPECT_EQ(reused.hdrType, StreamHdrType::HDR_TYPE_NONE);
  EXPECT_FALSE(reused.hasDisplayMetadata);
  EXPECT_FALSE(reused.hasLightMetadata);
  EXPECT_FALSE(reused.hasDoviMetadata);
  EXPECT_TRUE(reused.doviRpuData.empty());
  EXPECT_TRUE(reused.doviMetadataBlob.empty());

  reused.ResetFrameMetadata();
  reused.CopyRef(frameC);
  EXPECT_EQ(reused.identity.sequence, 3U);
  EXPECT_EQ(reused.lightMetadata.MaxCLL, 4000U);
  EXPECT_EQ(reused.doviRpuData.front(), 4000U & 0xffU);
}

TEST(TestVideoPicture, SourceResourceLayoutIgnoresColorAndDisplayMetadata)
{
  VideoPicture current;
  current.iWidth = 1920;
  current.iHeight = 1080;
  current.iDisplayWidth = 1920;
  current.iDisplayHeight = 1080;
  current.sourceColorState.layout =
      MakeSourceLayout(KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES, 1920, 1080,
                       AV_PIX_FMT_YUV420P10LE, 3, 10, 16);
  VideoPicture proposed;
  proposed.SetParams(current);
  proposed.iDisplayWidth = 1280;
  proposed.iDisplayHeight = 720;
  proposed.color_space = AVCOL_SPC_BT2020_NCL;
  proposed.color_range = 1;
  proposed.color_primaries = AVCOL_PRI_BT2020;
  proposed.color_transfer = AVCOL_TRC_SMPTE2084;
  proposed.chroma_position = AVCHROMA_LOC_TOPLEFT;
  proposed.colorBits = 12;
  proposed.hdrType = StreamHdrType::HDR_TYPE_DOLBYVISION;
  proposed.hasDisplayMetadata = true;
  proposed.hasLightMetadata = true;
  proposed.sourceColorState.classification =
      KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  proposed.sourceColorState.layout.cropLeft = 4;
  proposed.sourceColorState.layout.visibleWidth = 1916;

  EXPECT_TRUE(current.HasSameSourceResourceLayout(proposed));
  EXPECT_FALSE(current.IsSameParams(proposed));
}

TEST(TestVideoPicture, SourceResourceLayoutDetectsPhysicalDifferences)
{
  VideoPicture current;
  current.iWidth = 1920;
  current.iHeight = 1080;
  current.sourceColorState.layout =
      MakeSourceLayout(KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES, 1920, 1080,
                       AV_PIX_FMT_YUV420P10LE, 3, 10, 16);

  VideoPicture proposed;
  proposed.SetParams(current);
  ++proposed.sourceColorState.layout.planeCount;
  EXPECT_FALSE(current.HasSameSourceResourceLayout(proposed));
  proposed.SetParams(current);
  proposed.sourceColorState.layout.pixelFormat = AV_PIX_FMT_NV12;
  EXPECT_FALSE(current.HasSameSourceResourceLayout(proposed));
  proposed.SetParams(current);
  ++proposed.sourceColorState.layout.storageDepth;
  EXPECT_FALSE(current.HasSameSourceResourceLayout(proposed));
  proposed.SetParams(current);
  ++proposed.iWidth;
  EXPECT_FALSE(current.HasSameSourceResourceLayout(proposed));
}

TEST(TestLinuxRendererGLMetadata, ConsecutiveSlotsRetainIndependentFrameMetadata)
{
  VideoPicture frameA;
  PopulateHdrPicture(frameA, 1, 1000);
  VideoPicture frameB;
  frameB.identity = {7, 2, 11};
  VideoPicture frameC;
  PopulateHdrPicture(frameC, 3, 4000);

  const auto slotA = CTestLinuxRendererGL::CopyMetadata(frameA);
  const auto slotB = CTestLinuxRendererGL::CopyMetadata(frameB);
  const auto slotC = CTestLinuxRendererGL::CopyMetadata(frameC);

  EXPECT_TRUE(slotA.hasDisplay);
  EXPECT_TRUE(slotA.hasLight);
  EXPECT_TRUE(slotA.hasDovi);
  EXPECT_EQ(slotA.light.MaxCLL, 1000U);
  EXPECT_FALSE(slotB.hasDisplay);
  EXPECT_FALSE(slotB.hasLight);
  EXPECT_FALSE(slotB.hasDovi);
  EXPECT_TRUE(slotB.doviRpu.empty());
  EXPECT_TRUE(slotB.doviBlob.empty());
  EXPECT_EQ(slotC.light.MaxCLL, 4000U);
  EXPECT_NE(slotA.doviRpu, slotC.doviRpu);
}

TEST(TestLinuxRendererGLMetadata, ExplicitContentLightPresenceDoesNotDependOnMaxCll)
{
  VideoPicture picture;
  picture.identity = {7, 4, 11};
  picture.hasLightMetadata = true;
  picture.lightMetadata.MaxCLL = 0;
  picture.lightMetadata.MaxFALL = 321;

  const auto slot = CTestLinuxRendererGL::CopyMetadata(picture);
  EXPECT_TRUE(slot.hasLight);
  EXPECT_EQ(slot.light.MaxCLL, 0U);
  EXPECT_EQ(slot.light.MaxFALL, 321U);
}

TEST(TestLinuxRendererGLColorCapabilities, AdvertisesOnlyProgressiveProcessing)
{
  const auto capabilities = CLinuxRendererGL::GetProgressiveColorCapabilities();
#ifdef HAVE_LIBPLACEBO
  EXPECT_EQ(capabilities.sourceImport,
            KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE);
  EXPECT_EQ(capabilities.dolbyVision,
            KODI::VIDEO::DolbyVisionProcessingCapability::SINGLE_LAYER_NO_RESIDUAL);
  EXPECT_EQ(capabilities.hlg, KODI::VIDEO::HlgProcessingCapability::CONVERT_TO_PQ_OR_SDR);
  EXPECT_TRUE(capabilities.pqToneMapping);
  EXPECT_EQ(capabilities.hdr10Plus, KODI::VIDEO::Hdr10PlusCapability::PROCESS);
#else
  EXPECT_EQ(capabilities.sourceImport, KODI::VIDEO::SourceImportCapability::UNSUPPORTED);
#endif
  EXPECT_FALSE(capabilities.nativePlatformPresentation);
  EXPECT_NE(capabilities.sourceImport,
            KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE);
  EXPECT_NE(capabilities.dolbyVision,
            KODI::VIDEO::DolbyVisionProcessingCapability::NATIVE_PLATFORM);
  EXPECT_NE(capabilities.hdr10Plus, KODI::VIDEO::Hdr10PlusCapability::NATIVE_OUTPUT);
}
