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

class CTestLinuxRendererGLQualifiedExecutionAccess final : public CLinuxRendererGL
{
public:
  static KODI::VIDEO::RendererQualifiedExecutionAdmission Admit(
      const KODI::VIDEO::VideoColorRenderRequest& request,
      uint64_t rendererExecutionGeneration)
  {
    return EvaluateQualifiedExecutionAdmission(request, rendererExecutionGeneration);
  }

  static bool HasExactBinding(const KODI::VIDEO::VideoColorRenderRequest& request,
                              const RenderFrameHandle& handle,
                              const VideoPictureIdentity& identity,
                              uint64_t rendererExecutionGeneration)
  {
    return HasExactQualifiedExecutionBinding(request, handle, identity,
                                             rendererExecutionGeneration);
  }

  static bool CanExecuteRetained(const KODI::VIDEO::VideoColorRenderRequest& request,
                                 const RenderFrameHandle& handle,
                                 const VideoPictureIdentity& identity,
                                 uint64_t rendererExecutionGeneration)
  {
    return CanExecuteRetainedQualifiedRequest(request, handle, identity,
                                              rendererExecutionGeneration);
  }
};

KODI::VIDEO::VideoColorRenderRequest LinuxQualifiedExecutionRequest()
{
  using namespace KODI::VIDEO;

  VideoColorRenderRequest request;
  request.identity = {1, 2, 3};
  request.handle = {0, 5};
  request.rendererGeneration = 7;
  request.rendererExecutionGeneration = 19;
  request.displayGeneration = 11;
  request.settingsGeneration = 13;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.reason = PolicyReason::NONE;

  request.source.classification = VideoSourceClassification::HDR10;
  request.source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                             AVCOL_SPC_BT2020_NCL,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};

  request.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  request.source.layout.decodedWidth = 1920;
  request.source.layout.decodedHeight = 1088;
  request.source.layout.cropBottom = 8;
  request.source.layout.visibleWidth = 1920;
  request.source.layout.visibleHeight = 1080;
  request.source.layout.codedWidth = 1920;
  request.source.layout.codedHeight = 1088;
  request.source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  request.source.layout.planeCount = 2;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {
      10, 16, 6, VideoSamplePacking::MSB_ALIGNED};

  request.visibleCrop.bottom = 8;
  request.importedLayout = {
      2,
      2,
      {{{1, 0, 0}, {2, 1, 1}, {}}},
      {10, 16, 6, VideoSamplePacking::MSB_ALIGNED}};

  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  request.processing.colorMap.toneMapParameter = 1.0;

  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;

  const auto sourceScan = MakeVideoSourceScanStateFromFrame(false, false);
  request.fieldRequirement = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(24, 1, false, false, 0),
      VideoScanDeinterlaceIntent::NONE);

  return request;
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
            KODI::VIDEO::DolbyVisionProcessingCapability::RESHAPE_ONLY);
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

TEST(TestRendererQualifiedExecution,
     LinuxAdmissionAcceptsOnlyExactBoundQualifiedRequest)
{
  auto request = LinuxQualifiedExecutionRequest();
  request.rendererExecutionGeneration = 31;

  const auto admission =
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31);

#ifdef HAVE_LIBPLACEBO
  EXPECT_EQ(admission.rejection,
            KODI::VIDEO::RendererQualifiedExecutionRejection::NONE);
  ASSERT_TRUE(admission.IsAccepted());
  EXPECT_EQ(admission.disposition,
            KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION);
  EXPECT_EQ(admission.identity.sequence, request.identity.sequence);
  EXPECT_EQ(admission.handle, request.handle);
  EXPECT_EQ(admission.rendererGeneration, request.rendererGeneration);
  EXPECT_EQ(admission.rendererExecutionGeneration,
            request.rendererExecutionGeneration);
#else
  EXPECT_EQ(
      admission.rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
#endif
}

TEST(TestRendererQualifiedExecution,
     LinuxAdmissionRejectsUnboundAndWrongExecutionLifetimes)
{
  auto request = LinuxQualifiedExecutionRequest();
  request.rendererExecutionGeneration = 31;

  EXPECT_EQ(
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 0).rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  EXPECT_EQ(
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 30).rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  EXPECT_EQ(
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 32).rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);

  request.rendererExecutionGeneration = 0;

  EXPECT_EQ(
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31).rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::INVALID_REQUEST);
}

TEST(TestRendererQualifiedExecution,
     LinuxAdmissionRejectsMalformedAndNonProgressiveRequests)
{
  auto request = LinuxQualifiedExecutionRequest();
  request.rendererExecutionGeneration = 31;
  request.processing.path = KODI::VIDEO::ProcessingPath::DIRECT;

  EXPECT_EQ(
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31).rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::INVALID_REQUEST);

  request = LinuxQualifiedExecutionRequest();
  request.rendererExecutionGeneration = 31;
  request.scanMode = KODI::VIDEO::SourceScanMode::INTERLACED;
  const auto sourceScan = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, true);
  request.fieldRequirement = KODI::VIDEO::MakeVideoFieldProcessingRequirement(
      sourceScan, KODI::VIDEO::MakeVideoExecutionScanStateFromSource(sourceScan),
      KODI::VIDEO::MakeVideoSourceTemporalState(25, 1, false, false, 0),
      KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB);

  EXPECT_EQ(
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31).rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
}

TEST(TestRendererQualifiedExecution,
     LinuxAdmissionRequiresQualifiedProcessingFallbackAuthority)
{
  auto request = LinuxQualifiedExecutionRequest();
  request.rendererExecutionGeneration = 31;
  request.execution =
      KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK;
  request.disposition =
      KODI::VIDEO::PolicyDisposition::SAFE_FALLBACK;
  request.safeFallbackExecution =
      KODI::VIDEO::SafeFallbackExecution::QUALIFIED_PROCESSING;

  const auto authorized =
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31);

#ifdef HAVE_LIBPLACEBO
  EXPECT_TRUE(authorized.IsAccepted());
  EXPECT_EQ(
      authorized.disposition,
      KODI::VIDEO::RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK);
#else
  EXPECT_EQ(
      authorized.rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
#endif

  request.safeFallbackExecution =
      KODI::VIDEO::SafeFallbackExecution::DIRECT_PRESENTATION;

  EXPECT_EQ(
      CTestLinuxRendererGLQualifiedExecutionAccess::Admit(request, 31).rejection,
      KODI::VIDEO::RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED);
}

TEST(TestRendererQualifiedExecution,
     LinuxBindingRejectsStaleHandleIdentityAndReplacementLifetime)
{
  auto request = LinuxQualifiedExecutionRequest();
  request.rendererExecutionGeneration = 31;

  EXPECT_TRUE(
      CTestLinuxRendererGLQualifiedExecutionAccess::HasExactBinding(
          request, request.handle, request.identity, 31));
  EXPECT_TRUE(
      CTestLinuxRendererGLQualifiedExecutionAccess::CanExecuteRetained(
          request, request.handle, request.identity, 31));

  auto staleHandle = request.handle;
  ++staleHandle.generation;

  EXPECT_FALSE(
      CTestLinuxRendererGLQualifiedExecutionAccess::HasExactBinding(
          request, staleHandle, request.identity, 31));
  EXPECT_FALSE(
      CTestLinuxRendererGLQualifiedExecutionAccess::CanExecuteRetained(
          request, staleHandle, request.identity, 31));

  auto staleIdentity = request.identity;
  ++staleIdentity.sequence;

  EXPECT_FALSE(
      CTestLinuxRendererGLQualifiedExecutionAccess::HasExactBinding(
          request, request.handle, staleIdentity, 31));
  EXPECT_FALSE(
      CTestLinuxRendererGLQualifiedExecutionAccess::CanExecuteRetained(
          request, request.handle, staleIdentity, 31));

  // A successor with equivalent policy capabilities still has a distinct
  // renderer execution lifetime.
  EXPECT_FALSE(
      CTestLinuxRendererGLQualifiedExecutionAccess::HasExactBinding(
          request, request.handle, request.identity, 32));
  EXPECT_FALSE(
      CTestLinuxRendererGLQualifiedExecutionAccess::CanExecuteRetained(
          request, request.handle, request.identity, 32));
}
