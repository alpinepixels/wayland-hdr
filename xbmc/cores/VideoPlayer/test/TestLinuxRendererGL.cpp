/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/VideoRenderers/LinuxRendererGL.h"

#include <gtest/gtest.h>

#include <type_traits>
#include <utility>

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
  picture.doviMaxPqY = 0.5F + static_cast<float>(metadataSeed) / 100.0F;
  picture.doviRpuData = {static_cast<uint8_t>(metadataSeed), 2, 3};
  picture.doviMetadataBlob = {static_cast<uint8_t>(metadataSeed), 5, 6};
  picture.hasDisplayMetadata = true;
  picture.displayMetadata.has_primaries = 1;
  picture.displayMetadata.display_primaries[0][0] = {metadataSeed, 100};
  picture.hasLightMetadata = true;
  picture.lightMetadata.MaxCLL = metadataSeed;
  picture.lightMetadata.MaxFALL = metadataSeed + 1;
}
} // namespace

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
  EXPECT_FALSE(capabilities.dolbyVisionNlqReshape);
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

TEST(TestLinuxRendererGLColorCapabilities,
     DirectOnlyCapabilitiesDoNotAdvertiseQualifiedProcessing)
{
  const auto capabilities = CLinuxRendererGL::GetDirectOnlyColorCapabilities();

#ifdef HAVE_LIBPLACEBO
  // Preserve the progressive import fact for direct compatible presentation,
  // while ensuring policy cannot construct a libplacebo request that this
  // concrete renderer will reject at admission.
  EXPECT_EQ(capabilities.sourceImport,
            KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE);
#endif
  EXPECT_EQ(capabilities.dolbyVision,
            KODI::VIDEO::DolbyVisionProcessingCapability::NONE);
  EXPECT_FALSE(capabilities.dolbyVisionNlqReshape);
  EXPECT_EQ(capabilities.hlg, KODI::VIDEO::HlgProcessingCapability::NONE);
  EXPECT_EQ(capabilities.hdr10Plus, KODI::VIDEO::Hdr10PlusCapability::NONE);
  EXPECT_FALSE(capabilities.pqToneMapping);
}

TEST(TestLinuxRendererGLRenderTargetPreparation, ExposesBoundedCopiedSnapshotContract)
{
  static_assert(std::is_same_v<
                decltype(std::declval<const CLinuxRendererGL&>()
                             .GetOutputPreparationRenderTargetSnapshot()),
                KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot>);
  SUCCEED();
}
