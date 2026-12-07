/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufExportAdapter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboDmaBufImporter.h"

#include <array>
#include <cerrno>
#include <memory>
#include <tuple>
#include <vector>

#include <drm_fourcc.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>
#include <va/va_drmcommon.h>

extern "C"
{
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
}

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
enum class Event
{
  ACQUIRE,
  EXPORT,
  SYNC,
  LEASE,
  TEXTURE,
  LIFETIME_RELEASE,
};

std::vector<Event> g_events;
int g_gpu;
int g_textures[4];
pl_fmt_t g_formats[4]{};

struct VaapiExportState
{
  VADRMPRIMESurfaceDescriptor descriptor{};
  VAStatus exportStatus{VA_STATUS_SUCCESS};
  VAStatus syncStatus{VA_STATUS_SUCCESS};
  uint32_t memoryType{};
  uint32_t flags{};
  int acquired{};
  int released{};
};

VaapiExportState g_vaapi;

GraphicsExecutionContextIdentity Context(uint64_t generation = 3)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

LibplaceboBackendSnapshot MakeBackendSnapshot(uint64_t generation = 3)
{
  return {reinterpret_cast<pl_log>(uintptr_t{1}),
          reinterpret_cast<pl_gpu>(&g_gpu),
          Context(generation),
          {true, false, true, PL_MAX_PLANES, true, true},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation}};
}

class CTestBuffer final : public CVideoBuffer
{
public:
  CTestBuffer() : CVideoBuffer(7) {}
};

class CTrackingLifetime final : public IImportedSourceLifetime
{
public:
  ~CTrackingLifetime() override { g_events.emplace_back(Event::LIFETIME_RELEASE); }
};

class CTestContextObserver final : public IGraphicsExecutionContextObserver
{
public:
  [[nodiscard]] GraphicsExecutionContextObservation Observe() const override
  {
    return {Context(), true};
  }
};


uint32_t VaFourcc(AVPixelFormat format)
{
  switch (format)
  {
    case AV_PIX_FMT_NV12:
      return VA_FOURCC_NV12;
    case AV_PIX_FMT_P010:
      return VA_FOURCC_P010;
    case AV_PIX_FMT_P012:
      return VA_FOURCC_P012;
    case AV_PIX_FMT_P016:
      return VA_FOURCC_P016;
    default:
      return 0;
  }
}

uint8_t SampleDepth(AVPixelFormat format)
{
  switch (format)
  {
    case AV_PIX_FMT_P010:
      return 10;
    case AV_PIX_FMT_P012:
      return 12;
    case AV_PIX_FMT_P016:
      return 16;
    default:
      return 8;
  }
}

uint8_t BitShift(AVPixelFormat format)
{
  switch (format)
  {
    case AV_PIX_FMT_P010:
      return 6;
    case AV_PIX_FMT_P012:
      return 4;
    default:
      return 0;
  }
}

ExternalImageDescriptor DescriptorForFormat(
    AVPixelFormat format,
    bool sharedObject = true)
{
  const bool wide = format != AV_PIX_FMT_NV12;
  const uint32_t sourceFormat = VaFourcc(format);

  const uint64_t stride = wide ? 32U : 16U;

  ExternalImageDescriptor descriptor;

  descriptor.width = 16;
  descriptor.height = 8;
  descriptor.sourceFormat = {
      sourceFormat};

  const uint32_t objectCount =
      sharedObject ? 1U : 2U;

  for (uint32_t index = 0;
       index < objectCount;
       ++index)
  {
    descriptor.objects.emplace_back(
        ExternalImageHandle{
            dup(STDIN_FILENO)},
        4096,
        ExternalImageModifier::Explicit(
            DRM_FORMAT_MOD_LINEAR));
  }

  descriptor.layers = {
      {
          0,
          {
              wide
                  ? DRM_FORMAT_R16
                  : DRM_FORMAT_R8},
          0,
          0,
          stride,
      },
      {
          1,
          {
              wide
                  ? DRM_FORMAT_GR1616
                  : DRM_FORMAT_GR88},
          sharedObject ? 0U : 1U,
          0,
          stride,
      },
  };

  return descriptor;
}


KODI::VIDEO::VideoDecodedImageDescription DecodedImageForFormat(AVPixelFormat format)
{
  const uint8_t sampleDepth = SampleDepth(format);
  const uint8_t storageDepth = format == AV_PIX_FMT_NV12 ? 8U : 16U;
  const uint8_t bitShift = BitShift(format);
  const bool wide = format != AV_PIX_FMT_NV12;

  KODI::VIDEO::VideoDecodedImageDescription
      decoded;

  decoded.sourceLayoutKind =
      VideoSourceLayoutKind::HARDWARE_PLANES;

  decoded.organization =
      VideoSourcePixelOrganization::YUV;

  decoded.chromaSubsampling = {
      true,
      1,
      1};

  decoded.decodedWidth = 16;
  decoded.decodedHeight = 8;

  decoded.packing = {
      sampleDepth,
      storageDepth,
      bitShift,
      bitShift == 0
          ? VideoSamplePacking::LSB_ALIGNED
          : VideoSamplePacking::MSB_ALIGNED};

  KODI::VIDEO::VideoDecodedImagePlaneDescription y;

  y.planeIndex = 0;
  y.width = 16;
  y.height = 8;
  y.componentCount = 1;

  y.components[0] = {
      VideoSourceComponentSemantic::LUMA,
      0,
      sampleDepth,
      bitShift,
      0,
      wide ? 2U : 1U};

  KODI::VIDEO::VideoDecodedImagePlaneDescription uv;

  uv.planeIndex = 1;
  uv.width = 8;
  uv.height = 4;
  uv.componentCount = 2;

  uv.components[0] = {
      VideoSourceComponentSemantic::CHROMA_BLUE,
      1,
      sampleDepth,
      bitShift,
      0,
      wide ? 4U : 2U};

  uv.components[1] = {
      VideoSourceComponentSemantic::CHROMA_RED,
      1,
      sampleDepth,
      bitShift,
      wide ? 2U : 1U,
      wide ? 4U : 2U};

  decoded.planes = {
      y,
      uv};

  return decoded;
}

VideoSourceLayout VaapiLayoutForFormat(AVPixelFormat format)
{
  auto source =
      KODI::VIDEO::BuildUnknownVideoSourceColorState(
          16,
          8,
          16,
          8,
          format);

  source.layout.kind =
      VideoSourceLayoutKind::HARDWARE_PLANES;

  return source.layout;
}

VideoSourceLayout VaapiLayout(bool p010 = false)
{
  return VaapiLayoutForFormat(p010 ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12);
}

void ConfigureVaapiDescriptorForFormat(AVPixelFormat format, bool sharedObject = true)
{
  g_vaapi = {};
  auto& descriptor = g_vaapi.descriptor;
  const bool wide = format != AV_PIX_FMT_NV12;
  descriptor.fourcc = VaFourcc(format);
  descriptor.width = 16;
  descriptor.height = 8;
  descriptor.num_objects = sharedObject ? 1 : 2;
  for (uint32_t index = 0; index < descriptor.num_objects; ++index)
  {
    descriptor.objects[index].fd = dup(STDIN_FILENO);
    descriptor.objects[index].size = 4096;
    descriptor.objects[index].drm_format_modifier = DRM_FORMAT_MOD_LINEAR;
  }
  descriptor.num_layers = 2;
  descriptor.layers[0].drm_format = wide ? DRM_FORMAT_R16 : DRM_FORMAT_R8;
  descriptor.layers[0].num_planes = 1;
  descriptor.layers[0].object_index[0] = 0;
  descriptor.layers[0].pitch[0] = wide ? 32 : 16;
  descriptor.layers[1].drm_format = wide ? DRM_FORMAT_GR1616 : DRM_FORMAT_GR88;
  descriptor.layers[1].num_planes = 1;
  descriptor.layers[1].object_index[0] = sharedObject ? 0 : 1;
  descriptor.layers[1].pitch[0] = wide ? 32 : 16;
}

void ConfigureVaapiDescriptor(bool p010 = false, bool sharedObject = true)
{
  ConfigureVaapiDescriptorForFormat(p010 ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12, sharedObject);
}

VAStatus ExportVaapiSurface(VADisplay,
                            VASurfaceID,
                            uint32_t memoryType,
                            uint32_t flags,
                            VADRMPRIMESurfaceDescriptor* descriptor)
{
  g_events.emplace_back(Event::EXPORT);
  g_vaapi.memoryType = memoryType;
  g_vaapi.flags = flags;
  if (g_vaapi.exportStatus == VA_STATUS_SUCCESS)
    *descriptor = g_vaapi.descriptor;
  return g_vaapi.exportStatus;
}

VAStatus SyncVaapiSurface(VADisplay, VASurfaceID)
{
  g_events.emplace_back(Event::SYNC);
  return g_vaapi.syncStatus;
}

void AcquireVaapiPicture(VAAPI::CVaapiRenderPicture&)
{
  ++g_vaapi.acquired;
  g_events.emplace_back(Event::ACQUIRE);
}

void ReleaseVaapiPicture(VAAPI::CVaapiRenderPicture&)
{
  ++g_vaapi.released;
  g_events.emplace_back(Event::LIFETIME_RELEASE);
}

VaapiDmaBufExportApi VaapiApi()
{
  return {ExportVaapiSurface, SyncVaapiSurface, AcquireVaapiPicture, ReleaseVaapiPicture};
}

void ConfigureVaapiPicture(VAAPI::CVaapiRenderPicture& picture, bool p010 = false)
{
  picture.valid = true;
  picture.vadsp = reinterpret_cast<VADisplay>(uintptr_t{1});
  picture.procPic.videoSurface = 7;
  picture.procPic.fourcc = p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
  picture.renderNodeDeviceIdentity = 19;
}

void ConfigureSurfaceLayoutForQualification(VAAPI::CVaapiRenderPicture& picture,
                                            AVPixelFormat format)
{
  auto source = KODI::VIDEO::BuildUnknownVideoSourceColorState(
      16, 8, 16, 8, format);

  ASSERT_TRUE(source.IsStructurallyValid());

  // The FFmpeg production path marks this same descriptor-qualified resource
  // as HARDWARE_PLANES because the decoded AVFrame itself is AV_PIX_FMT_VAAPI.
  source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;

  ASSERT_TRUE(source.IsStructurallyValid());
  ASSERT_TRUE(source.layout.pixelStructure.IsSpecified());
  ASSERT_TRUE(source.layout.pixelStructure.IsStructurallyValid());

  picture.DVDPic.sourceColorState = source;
}

class CExporter final : public IVaapiDmaBufExportAdapter
{
public:
  LibplaceboFrameImportAdmission admission{LibplaceboFrameImportAdmission::ACCEPTED};
  ExternalImageDeviceDomainIdentity domain{19};
  bool p010{};
  AVPixelFormat format{AV_PIX_FMT_NONE};
  bool sharedObject{true};
  bool publishReadiness{true};
  bool exported{};

  LibplaceboFrameImportAdmission CanExportSecondary(
      const SecondaryVideoContributorFrame&) const override
  {
    return admission;
  }

  VaapiDmaBufExportResult ExportSecondary(
      const SecondaryVideoContributorFrame&, const LibplaceboResourceIdentity& resource) override
  {
    CTestBuffer buffer;
    return Export(buffer, {}, resource);
  }

  LibplaceboFrameImportAdmission CanExport(const CVideoBuffer*,
                                           const VideoSourceLayout&) const override
  {
    return admission;
  }

  VaapiDmaBufExportResult Export(
      CVideoBuffer&,
      const VideoSourceLayout&,
      const LibplaceboResourceIdentity& resource) override
  {
    exported = true;

    g_events.emplace_back(
        Event::EXPORT);

    VaapiDmaBufExportResult result;

    if (admission !=
        LibplaceboFrameImportAdmission::ACCEPTED)
    {
      result.status =
          LibplaceboOperationStatus::
              UNSUPPORTED_SOURCE_RESOURCE;

      return result;
    }

    result.status =
        LibplaceboOperationStatus::SUCCESS;

    const auto sourceFormat =
        format == AV_PIX_FMT_NONE ? (p010 ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12) : format;
    result.descriptor = DescriptorForFormat(sourceFormat, sharedObject);

    result.decodedImage =
        DecodedImageForFormat(sourceFormat);

    result.decodeDeviceDomain =
        domain;

    result.sourceLifetime =
        std::make_unique<
            CTrackingLifetime>();

    result.exportIdentity = {1, 1};
    if (publishReadiness)
      result.readiness = ProducerReadinessEvidence::ProducerSynchronized(
          resource, domain, result.exportIdentity);

    return result;
  }
};

class CBackend final : public ILibplaceboBackend
{
public:
  LibplaceboBackendSnapshot snapshot{MakeBackendSnapshot()};
  LibplaceboBackendSnapshot Snapshot() const override { return snapshot; }
  LibplaceboBackendExecutionLease AcquireExecutionLease(
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain) const override
  {
    g_events.emplace_back(Event::LEASE);
    return {context, domain, LibplaceboExecutionLeaseStatus::ACCEPTED};
  }
  void Shutdown() override {}
};

class CDomain final : public IExternalImageDeviceDomainProvider
{
public:
  ExternalImageDeviceDomainIdentity domain{19};
  ExternalImageDeviceDomainIdentity DeviceDomain() const override { return domain; }
};

pl_fmt FindFourcc(pl_gpu, uint32_t fourcc)
{
  for (auto& format : g_formats)
    if (format.fourcc == fourcc)
      return &format;
  return nullptr;
}

bool HasModifier(pl_fmt, uint64_t)
{
  return true;
}

pl_tex CreateTexture(pl_gpu, const pl_tex_params*)
{
  g_events.emplace_back(Event::TEXTURE);
  const auto count = static_cast<int>(std::count(g_events.begin(), g_events.end(), Event::TEXTURE));
  return reinterpret_cast<pl_tex>(&g_textures[count - 1]);
}

void DestroyTexture(pl_gpu, pl_tex* texture)
{
  *texture = nullptr;
}

LibplaceboFrameImportRequest Request(VideoPicture& picture)
{
  return {&picture, PresentationResourceLease::Primary({1, 2}), Context(), MakeBackendSnapshot(), {}};
}

LibplaceboSecondaryContributorImportRequest SecondaryRequest()
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  if (!frame)
    return {};
  frame->format = AV_PIX_FMT_VAAPI;
  frame->hw_frames_ctx = av_buffer_alloc(1); // Opaque token for the mock exporter.
  if (!frame->hw_frames_ctx)
    return {};
  auto created = SecondaryVideoContributorFrame::Create(
      {71, 5}, std::move(frame), {}, std::nullopt, 3);
  if (!created.IsCreated())
    return {};
  return {std::make_shared<const SecondaryVideoContributorFrame>(std::move(*created.contributor)),
          {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt,
           PresentationResourceLeaseIdentity{71, 3}}, Context(), MakeBackendSnapshot()};
}

std::unique_ptr<IExternalImageRealizer> DirectImporter()
{
  return std::make_unique<COpenGLLibplaceboDmaBufImporter>(
      LibplaceboDmaBufImportApi{FindFourcc, HasModifier, CreateTexture, DestroyTexture});
}


TEST(
    LibplaceboExternalImageTopologyTest,
    ValidatesThreePlane422TwelveBitWithoutGraphicsBackend)
{
  KODI::VIDEO::VideoDecodedImageDescription
      decoded;

  decoded.sourceLayoutKind =
      VideoSourceLayoutKind::HARDWARE_PLANES;

  decoded.organization =
      VideoSourcePixelOrganization::YUV;

  decoded.chromaSubsampling = {
      true,
      1,
      0};

  decoded.decodedWidth = 3840;
  decoded.decodedHeight = 2160;

  decoded.packing = {
      12,
      16,
      0,
      VideoSamplePacking::LSB_ALIGNED};

  KODI::VIDEO::VideoDecodedImagePlaneDescription y;
  y.planeIndex = 0;
  y.width = 3840;
  y.height = 2160;
  y.componentCount = 1;
  y.components[0] = {
      VideoSourceComponentSemantic::LUMA,
      0,
      12,
      0,
      0,
      2};

  KODI::VIDEO::VideoDecodedImagePlaneDescription cb;
  cb.planeIndex = 1;
  cb.width = 1920;
  cb.height = 2160;
  cb.componentCount = 1;
  cb.components[0] = {
      VideoSourceComponentSemantic::CHROMA_BLUE,
      1,
      12,
      0,
      0,
      2};

  KODI::VIDEO::VideoDecodedImagePlaneDescription cr;
  cr.planeIndex = 2;
  cr.width = 1920;
  cr.height = 2160;
  cr.componentCount = 1;
  cr.components[0] = {
      VideoSourceComponentSemantic::CHROMA_RED,
      2,
      12,
      0,
      0,
      2};

  decoded.planes = {
      y,
      cb,
      cr};

  ASSERT_TRUE(
      decoded.IsStructurallyValid());

  ExternalImageDescriptor descriptor;

  descriptor.width = 3840;
  descriptor.height = 2160;

  // Transport identity only. It does not define decoded semantics.
  descriptor.sourceFormat = {
      static_cast<uint32_t>(
          VA_FOURCC_P010)};

  descriptor.objects.emplace_back(
      ExternalImageHandle{
          dup(STDIN_FILENO)},
      64U * 1024U * 1024U,
      ExternalImageModifier::Explicit(
          DRM_FORMAT_MOD_LINEAR));

  descriptor.layers = {
      {
          0,
          {DRM_FORMAT_R16},
          0,
          0,
          7680,
      },
      {
          1,
          {DRM_FORMAT_R16},
          0,
          32U * 1024U * 1024U,
          3840,
      },
      {
          2,
          {DRM_FORMAT_R16},
          0,
          48U * 1024U * 1024U,
          3840,
      },
  };

  ASSERT_TRUE(
      descriptor.IsStructurallyValid());

  EXPECT_TRUE(
      IsLibplaceboExternalImageTopologyCompatible(
          descriptor,
          decoded));

  descriptor.height = 2176;
  EXPECT_TRUE(
      IsLibplaceboExternalImageTopologyCompatible(
          descriptor,
          decoded));
  descriptor.height = 2160;

  const auto realized =
      DescribeLibplaceboImportedResourceLayout(
          decoded);

  ASSERT_TRUE(
      realized.has_value());

  ASSERT_EQ(
      realized->planes.size(),
      3U);

  EXPECT_EQ(
      realized->sampleDepth,
      12U);

  EXPECT_EQ(
      realized->storageDepth,
      16U);

  EXPECT_EQ(
      realized->bitShift,
      0U);

  EXPECT_EQ(
      realized->planes[0]
          .componentMapping[0],
      PL_CHANNEL_Y);

  EXPECT_EQ(
      realized->planes[1]
          .componentMapping[0],
      PL_CHANNEL_CB);

  EXPECT_EQ(
      realized->planes[2]
          .componentMapping[0],
      PL_CHANNEL_CR);

  descriptor.width = 1920;

  EXPECT_FALSE(
      IsLibplaceboExternalImageTopologyCompatible(
          descriptor,
          decoded));

  descriptor.width = 3840;

  descriptor.layers[1].planeIndex = 2;

  EXPECT_FALSE(
      IsLibplaceboExternalImageTopologyCompatible(
          descriptor,
          decoded));
}

class VaapiDmaBufFrameImporterTest : public testing::Test
{
protected:
  CTestContextObserver contextObserver;

  void SetUp() override
  {
    g_events.clear();
    g_vaapi = {};
    for (auto& format : g_formats)
      format = {};
    g_formats[0].fourcc = DRM_FORMAT_R8;
    g_formats[1].fourcc = DRM_FORMAT_GR88;
    g_formats[2].fourcc = DRM_FORMAT_R16;
    g_formats[3].fourcc = DRM_FORMAT_GR1616;
    for (auto& format : g_formats)
      format.caps = static_cast<pl_fmt_caps>(
          PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_BLITTABLE);
  }
};
} // namespace

TEST_F(VaapiDmaBufFrameImporterTest, UnsupportedSourceRejectsBeforeExport)
{
  CTestBuffer buffer;
  VideoPicture picture;
  picture.videoBuffer = &buffer;
  CExporter exporter;
  exporter.admission = LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  CBackend backend;
  CDomain domain;
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};

  const auto result = importer.Import(Request(picture));
  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  EXPECT_FALSE(exporter.exported);
  EXPECT_TRUE(g_events.empty());
}

TEST_F(VaapiDmaBufFrameImporterTest,
       NativeP010SurfaceValidatesQualifiedSourceLayoutWithoutMutation)
{
  VAAPI::CVaapiRenderPicture picture{8};
  ConfigureVaapiPicture(picture, true);
  ConfigureSurfaceLayoutForQualification(picture, AV_PIX_FMT_P010);

  const VideoSourceLayout before =
      picture.DVDPic.sourceColorState.layout;

  ASSERT_TRUE(picture.QualifySourceLayoutForSurface());

  const auto& layout =
      picture.DVDPic.sourceColorState.layout;

  // Qualifying the VA transport must not manufacture or rewrite source truth.
  EXPECT_TRUE(KODI::VIDEO::HasSameSourceLayout(before, layout));

  EXPECT_EQ(layout.kind, VideoSourceLayoutKind::HARDWARE_PLANES);
  EXPECT_EQ(layout.pixelFormat, AV_PIX_FMT_P010);
  EXPECT_EQ(layout.planeCount, 2);
  EXPECT_EQ(layout.sampleDepth, 10);
  EXPECT_EQ(layout.storageDepth, 16);
  EXPECT_EQ(layout.packing.sampleDepth, 10);
  EXPECT_EQ(layout.packing.storageDepth, 16);
  EXPECT_EQ(layout.packing.bitShift, 6);
  EXPECT_EQ(layout.packing.alignment,
            VideoSamplePacking::MSB_ALIGNED);

  ASSERT_TRUE(layout.pixelStructure.IsSpecified());
  EXPECT_EQ(layout.pixelStructure.planeCount, 2);
  EXPECT_EQ(layout.pixelStructure.sampleDepth, 10);
  EXPECT_TRUE(layout.pixelStructure.chromaSubsampling.applicable);
  EXPECT_EQ(layout.pixelStructure.chromaSubsampling.widthShift, 1);
  EXPECT_EQ(layout.pixelStructure.chromaSubsampling.heightShift, 1);

  CVaapiDmaBufExportAdapter adapter{VaapiApi()};
  EXPECT_EQ(adapter.CanExport(&picture, layout),
            LibplaceboFrameImportAdmission::ACCEPTED);
}

TEST_F(VaapiDmaBufFrameImporterTest,
       NativeSurfaceFormatMismatchFailsWithoutRewritingSourceLayout)
{
  VAAPI::CVaapiRenderPicture picture{8};

  // Physical VA transport says P010...
  ConfigureVaapiPicture(picture, true);

  // ...while decoded source truth says NV12.
  ConfigureSurfaceLayoutForQualification(picture, AV_PIX_FMT_NV12);

  const VideoSourceLayout before =
      picture.DVDPic.sourceColorState.layout;

  EXPECT_FALSE(picture.QualifySourceLayoutForSurface());

  const auto& layout =
      picture.DVDPic.sourceColorState.layout;

  // Rejection observes the mismatch; it must not "repair" it by replacing
  // source facts with values inferred from procPic.fourcc.
  EXPECT_TRUE(KODI::VIDEO::HasSameSourceLayout(before, layout));

  EXPECT_EQ(layout.pixelFormat, AV_PIX_FMT_NV12);
  EXPECT_EQ(layout.sampleDepth, 8);
  EXPECT_EQ(layout.storageDepth, 8);
  EXPECT_EQ(layout.packing.bitShift, 0);

  CVaapiDmaBufExportAdapter adapter{VaapiApi()};
  EXPECT_EQ(adapter.CanExport(&picture, layout),
            LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE);
}

TEST_F(VaapiDmaBufFrameImporterTest, ExactP0xxTransportPairsAreAdmittedAndCrossPairsRejected)
{
  struct Pair
  {
    uint32_t fourcc;
    AVPixelFormat format;
  };

  const std::array pairs{
      Pair{VA_FOURCC_P010, AV_PIX_FMT_P010},
      Pair{VA_FOURCC_P012, AV_PIX_FMT_P012},
      Pair{VA_FOURCC_P016, AV_PIX_FMT_P016},
  };

  for (const auto& pair : pairs)
  {
    VAAPI::CVaapiRenderPicture picture{8};
    ConfigureVaapiPicture(picture);
    picture.procPic.fourcc = pair.fourcc;
    ConfigureSurfaceLayoutForQualification(picture, pair.format);

    CVaapiDmaBufExportAdapter adapter{VaapiApi()};
    EXPECT_EQ(adapter.CanExport(&picture, picture.DVDPic.sourceColorState.layout),
              LibplaceboFrameImportAdmission::ACCEPTED)
        << pair.fourcc;
  }

  VAAPI::CVaapiRenderPicture crossPair{8};
  ConfigureVaapiPicture(crossPair);
  crossPair.procPic.fourcc = VA_FOURCC_P012;
  ConfigureSurfaceLayoutForQualification(crossPair, AV_PIX_FMT_P016);
  CVaapiDmaBufExportAdapter adapter{VaapiApi()};
  EXPECT_EQ(adapter.CanExport(&crossPair, crossPair.DVDPic.sourceColorState.layout),
            LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE);
}

TEST_F(VaapiDmaBufFrameImporterTest,
       MissingQualifiedSourceTopologyFailsWithoutMutation)
{
  VAAPI::CVaapiRenderPicture picture{8};
  ConfigureVaapiPicture(picture, true);
  ConfigureSurfaceLayoutForQualification(picture, AV_PIX_FMT_P010);

  picture.DVDPic.sourceColorState.layout.pixelStructure = {};

  const VideoSourceLayout before =
      picture.DVDPic.sourceColorState.layout;

  EXPECT_FALSE(picture.QualifySourceLayoutForSurface());

  const auto& layout =
      picture.DVDPic.sourceColorState.layout;

  EXPECT_TRUE(KODI::VIDEO::HasSameSourceLayout(before, layout));
  EXPECT_FALSE(layout.pixelStructure.IsSpecified());
  EXPECT_EQ(layout.pixelFormat, AV_PIX_FMT_P010);
  EXPECT_EQ(layout.packing.bitShift, 6);
}


TEST_F(
    VaapiDmaBufFrameImporterTest,
    AdapterSeparatesDecodedSemanticsFromPhysicalTransport)
{
  for (const bool p010 : {false, true})
  {
    ConfigureVaapiDescriptor(
        p010,
        false);

    VAAPI::CVaapiRenderPicture picture{8};

    ConfigureVaapiPicture(
        picture,
        p010);

    const VideoSourceLayout sourceLayout =
        VaapiLayout(
            p010);

    ASSERT_TRUE(
        sourceLayout.IsStructurallyValid());

    const auto expectedDecoded =
        KODI::VIDEO::DescribeDecodedImage(
            sourceLayout);

    ASSERT_TRUE(
        expectedDecoded.has_value());

    ASSERT_TRUE(
        expectedDecoded->IsStructurallyValid());

    CVaapiDmaBufExportAdapter adapter{
        VaapiApi()};

    auto result =
        adapter.Export(
            picture,
            sourceLayout);

    ASSERT_EQ(
        result.status,
        LibplaceboOperationStatus::SUCCESS);

    ASSERT_TRUE(
        result.descriptor.has_value());

    ASSERT_TRUE(
        result.decodedImage.has_value());

    const auto& decoded =
        *result.decodedImage;

    EXPECT_EQ(
        decoded.sourceLayoutKind,
        expectedDecoded->sourceLayoutKind);

    EXPECT_EQ(
        decoded.organization,
        expectedDecoded->organization);

    EXPECT_EQ(
        decoded.decodedWidth,
        expectedDecoded->decodedWidth);

    EXPECT_EQ(
        decoded.decodedHeight,
        expectedDecoded->decodedHeight);

    EXPECT_EQ(
        decoded.packing.sampleDepth,
        expectedDecoded->packing.sampleDepth);

    EXPECT_EQ(
        decoded.packing.storageDepth,
        expectedDecoded->packing.storageDepth);

    EXPECT_EQ(
        decoded.packing.bitShift,
        expectedDecoded->packing.bitShift);

    EXPECT_EQ(
        decoded.packing.alignment,
        expectedDecoded->packing.alignment);

    ASSERT_EQ(
        decoded.planes.size(),
        expectedDecoded->planes.size());

    for (std::size_t planeIndex = 0;
         planeIndex < decoded.planes.size();
         ++planeIndex)
    {
      const auto& actual =
          decoded.planes[planeIndex];

      const auto& expected =
          expectedDecoded->planes[planeIndex];

      EXPECT_EQ(
          actual.planeIndex,
          expected.planeIndex);

      EXPECT_EQ(
          actual.width,
          expected.width);

      EXPECT_EQ(
          actual.height,
          expected.height);

      EXPECT_EQ(
          actual.componentCount,
          expected.componentCount);

      for (uint8_t componentIndex = 0;
           componentIndex < actual.componentCount;
           ++componentIndex)
      {
        const auto& actualComponent =
            actual.components[
                componentIndex];

        const auto& expectedComponent =
            expected.components[
                componentIndex];

        EXPECT_EQ(
            actualComponent.semantic,
            expectedComponent.semantic);

        EXPECT_EQ(
            actualComponent.planeIndex,
            expectedComponent.planeIndex);

        EXPECT_EQ(
            actualComponent.sampleDepth,
            expectedComponent.sampleDepth);

        EXPECT_EQ(
            actualComponent.bitShift,
            expectedComponent.bitShift);

        EXPECT_EQ(
            actualComponent.byteOffset,
            expectedComponent.byteOffset);

        EXPECT_EQ(
            actualComponent.byteStep,
            expectedComponent.byteStep);
      }
    }

    const auto& external =
        *result.descriptor;

    // Export extent is physical observation from VA.
    EXPECT_EQ(
        external.width,
        g_vaapi.descriptor.width);

    EXPECT_EQ(
        external.height,
        g_vaapi.descriptor.height);

    ASSERT_EQ(
        external.layers.size(),
        decoded.planes.size());

    for (std::size_t planeIndex = 0;
         planeIndex < external.layers.size();
         ++planeIndex)
    {
      const auto& physical =
          external.layers[planeIndex];

      const auto& vaLayer =
          g_vaapi.descriptor.layers[
              planeIndex];

      EXPECT_EQ(
          physical.planeIndex,
          decoded.planes[planeIndex]
              .planeIndex);

      EXPECT_EQ(
          physical.format.value,
          vaLayer.drm_format);

      EXPECT_EQ(
          physical.objectIndex,
          vaLayer.object_index[0]);

      EXPECT_EQ(
          physical.offset,
          vaLayer.offset[0]);

      EXPECT_EQ(
          physical.stride,
          vaLayer.pitch[0]);
    }
  }
}

TEST_F(
    VaapiDmaBufFrameImporterTest,
    AdapterRejectsMissingQualifiedSourceTopologyBeforeExport)
{
  VAAPI::CVaapiRenderPicture picture{8};
  ConfigureVaapiPicture(picture);

  VideoSourceLayout layout =
      VaapiLayout();

  ASSERT_TRUE(layout.pixelStructure.IsSpecified());

  layout.pixelStructure = {};

  CVaapiDmaBufExportAdapter adapter{VaapiApi()};

  EXPECT_EQ(
      adapter.CanExport(&picture, layout),
      LibplaceboFrameImportAdmission::
          UNSUPPORTED_SOURCE);

  g_events.clear();

  const auto result =
      adapter.Export(picture, layout);

  EXPECT_EQ(
      result.status,
      LibplaceboOperationStatus::
          UNSUPPORTED_SOURCE_RESOURCE);

  EXPECT_FALSE(result.descriptor.has_value());
  EXPECT_FALSE(result.decodedImage.has_value());
  EXPECT_FALSE(result.sourceLifetime);

  // Admission failed before taking surface lifetime or asking VA
  // for a physical export descriptor.
  EXPECT_TRUE(g_events.empty());
}

TEST_F(VaapiDmaBufFrameImporterTest,
       AdapterExportsReadOnlySeparateLayersThenSyncsAndTransfersLifetime)
{
  ConfigureVaapiDescriptor();
  const int exportedFd = g_vaapi.descriptor.objects[0].fd;
  VAAPI::CVaapiRenderPicture picture{8};
  ConfigureVaapiPicture(picture);
  CVaapiDmaBufExportAdapter adapter{VaapiApi()};

  {
    const auto result = adapter.Export(picture, VaapiLayout());
    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(result.descriptor.has_value());
    ASSERT_TRUE(result.sourceLifetime);
    EXPECT_EQ(g_events, std::vector<Event>({Event::ACQUIRE, Event::EXPORT, Event::SYNC}));
    EXPECT_EQ(g_vaapi.memoryType, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2);
    EXPECT_EQ(g_vaapi.flags, VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS);
    ASSERT_EQ(result.descriptor->objects.size(), 1U);
    ASSERT_EQ(result.descriptor->layers.size(), 2U);
    EXPECT_EQ(result.descriptor->layers[0].objectIndex, 0U);
    EXPECT_EQ(result.descriptor->layers[1].objectIndex, 0U);
    EXPECT_EQ(result.descriptor->layers[0].format.value, DRM_FORMAT_R8);
    EXPECT_EQ(result.descriptor->layers[1].format.value, DRM_FORMAT_GR88);
    EXPECT_EQ(result.descriptor->objects[0].modifier.state, ExternalImageModifierState::EXPLICIT);
  }
  EXPECT_EQ(g_vaapi.acquired, 1);
  EXPECT_EQ(g_vaapi.released, 1);
  EXPECT_EQ(fcntl(exportedFd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
}

TEST_F(VaapiDmaBufFrameImporterTest, PaddedVaapiAllocationsCoverSemanticExtent)
{
  for (const bool p010 : {false, true})
  {
    ConfigureVaapiDescriptor(p010);
    g_vaapi.descriptor.height = 16;
    VAAPI::CVaapiRenderPicture picture{8};
    ConfigureVaapiPicture(picture, p010);
    CVaapiDmaBufExportAdapter adapter{VaapiApi()};

    const auto semanticLayout = VaapiLayout(p010);
    ASSERT_EQ(semanticLayout.decodedHeight, 8U);
    ASSERT_EQ(semanticLayout.visibleHeight, 8U);
    const auto result = adapter.Export(picture, semanticLayout);
    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(result.descriptor.has_value());
    ASSERT_TRUE(result.decodedImage.has_value());
    EXPECT_EQ(result.descriptor->width, 16U);
    EXPECT_EQ(result.descriptor->height, 16U);
    EXPECT_EQ(result.decodedImage->decodedWidth, 16U);
    EXPECT_EQ(result.decodedImage->decodedHeight, 16U);
    EXPECT_EQ(result.decodedImage->planes[0].width, 16U);
    EXPECT_EQ(result.decodedImage->planes[0].height, 16U);
    EXPECT_EQ(result.decodedImage->planes[1].width, 8U);
    EXPECT_EQ(result.decodedImage->planes[1].height, 8U);
    EXPECT_EQ(result.decodedImage->packing.sampleDepth, p010 ? 10U : 8U);
    EXPECT_EQ(result.decodedImage->packing.storageDepth, p010 ? 16U : 8U);
    EXPECT_EQ(result.decodedImage->packing.bitShift, p010 ? 6U : 0U);
  }
}

TEST_F(VaapiDmaBufFrameImporterTest, AdapterSyncFailureClosesAllFdsAndReleasesPicture)
{
  ConfigureVaapiDescriptor(false, false);
  const int firstFd = g_vaapi.descriptor.objects[0].fd;
  const int secondFd = g_vaapi.descriptor.objects[1].fd;
  g_vaapi.syncStatus = VA_STATUS_ERROR_OPERATION_FAILED;
  VAAPI::CVaapiRenderPicture picture{8};
  ConfigureVaapiPicture(picture);
  CVaapiDmaBufExportAdapter adapter{VaapiApi()};

  const auto result = adapter.Export(picture, VaapiLayout());
  EXPECT_EQ(result.status, LibplaceboOperationStatus::EXTERNAL_SYNC_FAILED);
  EXPECT_FALSE(result.descriptor.has_value());
  EXPECT_FALSE(result.sourceLifetime);
  EXPECT_EQ(g_events, std::vector<Event>(
                          {Event::ACQUIRE, Event::EXPORT, Event::SYNC, Event::LIFETIME_RELEASE}));
  EXPECT_EQ(g_vaapi.acquired, 1);
  EXPECT_EQ(g_vaapi.released, 1);
  EXPECT_EQ(fcntl(firstFd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
  EXPECT_EQ(fcntl(secondFd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
}

TEST_F(VaapiDmaBufFrameImporterTest, AdapterExportFailureSkipsSyncAndReleasesPicture)
{
  g_vaapi.exportStatus = VA_STATUS_ERROR_OPERATION_FAILED;
  VAAPI::CVaapiRenderPicture picture{8};
  ConfigureVaapiPicture(picture);
  CVaapiDmaBufExportAdapter adapter{VaapiApi()};

  const auto result = adapter.Export(picture, VaapiLayout());
  EXPECT_EQ(result.status, LibplaceboOperationStatus::EXTERNAL_EXPORT_FAILED);
  EXPECT_FALSE(result.descriptor.has_value());
  EXPECT_FALSE(result.sourceLifetime);
  EXPECT_EQ(g_events, std::vector<Event>({Event::ACQUIRE, Event::EXPORT, Event::LIFETIME_RELEASE}));
  EXPECT_EQ(g_vaapi.released, 1);
}

TEST_F(VaapiDmaBufFrameImporterTest, AdapterPreservesP010PackingAndImplicitModifier)
{
  ConfigureVaapiDescriptor(true, false);
  g_vaapi.descriptor.objects[0].drm_format_modifier = DRM_FORMAT_MOD_INVALID;
  VAAPI::CVaapiRenderPicture picture{8};
  ConfigureVaapiPicture(picture, true);
  CVaapiDmaBufExportAdapter adapter{VaapiApi()};

  const auto result = adapter.Export(picture, VaapiLayout(true));
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.descriptor.has_value());
  ASSERT_EQ(result.descriptor->objects.size(), 2U);
  ASSERT_EQ(result.descriptor->layers.size(), 2U);
  EXPECT_EQ(result.descriptor->objects[0].modifier.state,
            ExternalImageModifierState::IMPLICIT_OR_UNKNOWN);
  EXPECT_EQ(result.descriptor->objects[0].modifier.value, 0U);
  EXPECT_EQ(result.descriptor->layers[0].format.value, DRM_FORMAT_R16);
  EXPECT_EQ(result.descriptor->layers[1].format.value, DRM_FORMAT_GR1616);
EXPECT_EQ(result.descriptor->layers[1].objectIndex, 1U);
}

TEST_F(VaapiDmaBufFrameImporterTest, AdapterRejectsMalformedFirstScopeLayerTables)
{
  CVaapiDmaBufExportAdapter adapter{VaapiApi()};
  VAAPI::CVaapiRenderPicture picture{8};
  ConfigureVaapiPicture(picture);

  ConfigureVaapiDescriptor();
  g_vaapi.descriptor.layers[0].drm_format = DRM_FORMAT_GR88;
  EXPECT_EQ(adapter.Export(picture, VaapiLayout()).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);

  ConfigureVaapiDescriptor();
  g_vaapi.descriptor.layers[1].drm_format = DRM_FORMAT_R8;
  EXPECT_EQ(adapter.Export(picture, VaapiLayout()).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);

  ConfigureVaapiDescriptor();
  g_vaapi.descriptor.layers[1].num_planes = 2;
  EXPECT_EQ(adapter.Export(picture, VaapiLayout()).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);

  ConfigureVaapiDescriptor();
  g_vaapi.descriptor.layers[1].object_index[0] = 1;
  EXPECT_EQ(adapter.Export(picture, VaapiLayout()).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);

  ConfigureVaapiDescriptor();
  g_vaapi.descriptor.layers[0].pitch[0] = 0;
  EXPECT_EQ(adapter.Export(picture, VaapiLayout()).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);

  // ConfigureVaapiDescriptor resets the injected descriptor accounting for
  // each malformed variant; the final transaction still acquires/releases
  // exactly once and publishes no descriptor.
  EXPECT_EQ(g_vaapi.acquired, 1);
  EXPECT_EQ(g_vaapi.released, 1);
}

TEST_F(VaapiDmaBufFrameImporterTest, ExactDomainAndLeasePrecedeTextureImportAndLifetimeTransfers)
{
  CTestBuffer buffer;
  VideoPicture picture;
  picture.videoBuffer = &buffer;
  picture.sourceColorState.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  CExporter exporter;
  CBackend backend;
  CDomain domain;
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};

  {
    auto result = importer.Import(Request(picture));
    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(result.imported.has_value());
    EXPECT_TRUE(result.imported->HasImportedSourceLifetime());
    EXPECT_EQ(result.imported->planes.size(), 2U);
    EXPECT_EQ(g_events,
              std::vector<Event>({Event::EXPORT, Event::LEASE,
                                  Event::TEXTURE, Event::TEXTURE}));
  }
  EXPECT_EQ(g_events.back(), Event::LIFETIME_RELEASE);
}

TEST_F(VaapiDmaBufFrameImporterTest, Nv12TwoObjectAndP010SharedObjectPublishExactTwoPlaneBundles)
{
  CTestBuffer buffer;
  VideoPicture picture;
  picture.videoBuffer = &buffer;
  picture.sourceColorState.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  CBackend backend;
  CDomain domain;

  for (const auto [p010, sharedObject] : {std::pair{false, false}, std::pair{true, true}})
  {
    g_events.clear();
    CExporter exporter;
    exporter.p010 = p010;
    exporter.sharedObject = sharedObject;
    CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};

    const auto result = importer.Import(Request(picture));
    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(result.imported.has_value());
    ASSERT_EQ(result.imported->planes.size(), 2U);
    EXPECT_EQ(result.imported->layout.sampleDepth, p010 ? 10 : 8);
    EXPECT_EQ(result.imported->layout.storageDepth, p010 ? 16 : 8);
    EXPECT_EQ(result.imported->layout.bitShift, p010 ? 6 : 0);
    EXPECT_EQ(result.imported->externalLayout->objectCount, sharedObject ? 1U : 2U);
    EXPECT_EQ(result.imported->externalLayout->planes[1].objectIndex, sharedObject ? 0U : 1U);
  }
}

TEST_F(VaapiDmaBufFrameImporterTest, P012AndP016ExportAndImportPreserveExactPacking)
{
  for (const auto [format, sampleDepth, bitShift] :
       {std::tuple{AV_PIX_FMT_P012, uint8_t{12}, uint8_t{4}},
        std::tuple{AV_PIX_FMT_P016, uint8_t{16}, uint8_t{0}}})
  {
    ConfigureVaapiDescriptorForFormat(format);
    VAAPI::CVaapiRenderPicture picture{8};
    ConfigureVaapiPicture(picture);
    picture.procPic.fourcc = VaFourcc(format);
    ConfigureSurfaceLayoutForQualification(picture, format);

    CVaapiDmaBufExportAdapter adapter{VaapiApi()};
    const auto exported = adapter.Export(picture, picture.DVDPic.sourceColorState.layout);
    ASSERT_EQ(exported.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(exported.descriptor.has_value());
    ASSERT_TRUE(exported.decodedImage.has_value());
    EXPECT_EQ(exported.descriptor->layers[0].format.value, DRM_FORMAT_R16);
    EXPECT_EQ(exported.descriptor->layers[1].format.value, DRM_FORMAT_GR1616);
    EXPECT_EQ(exported.decodedImage->packing.sampleDepth, sampleDepth);
    EXPECT_EQ(exported.decodedImage->packing.storageDepth, 16U);
    EXPECT_EQ(exported.decodedImage->packing.bitShift, bitShift);

    CTestBuffer buffer;
    VideoPicture importedPicture;
    importedPicture.videoBuffer = &buffer;
    importedPicture.sourceColorState.layout = picture.DVDPic.sourceColorState.layout;
    CExporter exporter;
    exporter.format = format;
    CBackend backend;
    CDomain domain;
    CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};
    const auto imported = importer.Import(Request(importedPicture));
    ASSERT_EQ(imported.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(imported.imported.has_value());
    EXPECT_EQ(imported.imported->layout.sampleDepth, sampleDepth);
    EXPECT_EQ(imported.imported->layout.storageDepth, 16U);
    EXPECT_EQ(imported.imported->layout.bitShift, bitShift);
  }
}

TEST_F(VaapiDmaBufFrameImporterTest, P012AndP016RejectInconsistentSeparatedPhysicalLayers)
{
  for (const auto format : {AV_PIX_FMT_P012, AV_PIX_FMT_P016})
  {
    ConfigureVaapiDescriptorForFormat(format);
    VAAPI::CVaapiRenderPicture picture{8};
    ConfigureVaapiPicture(picture);
    picture.procPic.fourcc = VaFourcc(format);
    ConfigureSurfaceLayoutForQualification(picture, format);
    g_vaapi.descriptor.layers[1].drm_format = DRM_FORMAT_R8;

    CVaapiDmaBufExportAdapter adapter{VaapiApi()};
    EXPECT_EQ(adapter.Export(picture, picture.DVDPic.sourceColorState.layout).status,
              LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);
  }
}

TEST_F(VaapiDmaBufFrameImporterTest, MismatchedDomainRejectsBeforeTextureAndReleasesExportLifetime)
{
  CTestBuffer buffer;
  VideoPicture picture;
  picture.videoBuffer = &buffer;
  picture.sourceColorState.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  CExporter exporter;
  CBackend backend;
  CDomain domain;
  domain.domain = {20};
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};

  const auto result = importer.Import(Request(picture));
  EXPECT_EQ(result.status, LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  EXPECT_EQ(g_events, std::vector<Event>({Event::EXPORT, Event::LEASE, Event::LIFETIME_RELEASE}));
}

TEST_F(VaapiDmaBufFrameImporterTest, MissingDecodeOrImportDomainRejectsBeforeTextureCreation)
{
  CTestBuffer buffer;
  VideoPicture picture;
  picture.videoBuffer = &buffer;
  picture.sourceColorState.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  CBackend backend;

  CExporter missingDecode;
  missingDecode.domain = {};
  CDomain validImport;
  CVaapiDmaBufFrameImporter missingDecodeImporter{backend, validImport, missingDecode,
                                                  DirectImporter(), contextObserver};
  EXPECT_EQ(missingDecodeImporter.Import(Request(picture)).status,
            LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  EXPECT_EQ(g_events.back(), Event::LIFETIME_RELEASE);

  g_events.clear();
  CExporter validDecode;
  CDomain missingImport;
  missingImport.domain = {};
  CVaapiDmaBufFrameImporter missingImportImporter{backend, missingImport, validDecode,
                                                  DirectImporter(), contextObserver};
  EXPECT_EQ(missingImportImporter.Import(Request(picture)).status,
            LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  EXPECT_EQ(g_events, std::vector<Event>({Event::EXPORT, Event::LEASE, Event::LIFETIME_RELEASE}));
}

TEST_F(VaapiDmaBufFrameImporterTest, MissingProducerReadinessRejectsExternalImport)
{
  CTestBuffer buffer;
  VideoPicture picture;
  picture.videoBuffer = &buffer;
  picture.sourceColorState.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  CExporter exporter;
  exporter.publishReadiness = false;
  CBackend backend;
  CDomain domain;
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};

  const auto result = importer.Import(Request(picture));
  EXPECT_EQ(result.status, LibplaceboOperationStatus::EXTERNAL_SYNC_FAILED);
}
TEST_F(VaapiDmaBufFrameImporterTest, AdapterPublishesMonotonicExportSequenceAndExactSurfaceIdentity)
{
  ConfigureVaapiDescriptor();
  VAAPI::CVaapiRenderPicture picture{7};
  ConfigureVaapiPicture(picture);
  CVaapiDmaBufExportAdapter adapter{VaapiApi()};

  auto first = adapter.Export(picture, VaapiLayout());
  ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(first.exportIdentity.IsValid());
  EXPECT_EQ(first.exportIdentity.sequence, 1U);
  EXPECT_EQ(first.exportIdentity.sourceResourceId, 7U);

  first.sourceLifetime.reset();
  first.descriptor.reset();

  ConfigureVaapiDescriptor();
  picture.procPic.videoSurface = 23;
  auto second = adapter.Export(picture, VaapiLayout());
  ASSERT_EQ(second.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(second.exportIdentity.IsValid());
  EXPECT_EQ(second.exportIdentity.sequence, 2U);
  EXPECT_GT(second.exportIdentity.sequence, first.exportIdentity.sequence);
  EXPECT_EQ(second.exportIdentity.sourceResourceId, 23U);
}

TEST_F(VaapiDmaBufFrameImporterTest, SecondaryImportRetainsContributorThroughRetirement)
{
  CExporter exporter;
  exporter.p010 = true;
  CBackend backend;
  CDomain domain;
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};
  auto request = SecondaryRequest();
  ASSERT_TRUE(request.IsStructurallyValid());
  std::weak_ptr<const SecondaryVideoContributorFrame> owner = request.contributor;
  EXPECT_EQ(importer.CanImportSecondary(request), LibplaceboFrameImportAdmission::ACCEPTED);
  EXPECT_FALSE(exporter.exported);
  auto result = importer.ImportSecondary(request);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  EXPECT_EQ(result.imported->resource, request.resource);
  EXPECT_EQ(result.imported->planes.size(), 2U);
  request.contributor.reset();
  EXPECT_FALSE(owner.expired());
  auto stale = MakeBackendSnapshot(4);
  EXPECT_EQ(importer.Retire(*result.imported, stale), LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_FALSE(owner.expired());
  EXPECT_EQ(importer.Retire(*result.imported, backend.snapshot), LibplaceboOperationStatus::SUCCESS);
  EXPECT_TRUE(owner.expired());
  EXPECT_EQ(g_events.back(), Event::LIFETIME_RELEASE);
}

TEST_F(VaapiDmaBufFrameImporterTest, SecondaryRejectsWrongLeaseAndUnqualifiedDevice)
{
  CExporter exporter;
  CBackend backend;
  CDomain domain;
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};
  auto request = SecondaryRequest();
  ASSERT_TRUE(request.IsStructurallyValid());
  request.resource.auxiliaryIdentity->lifetimeGeneration = 4;
  EXPECT_EQ(importer.CanImportSecondary(request), LibplaceboFrameImportAdmission::INVALID_REQUEST);
  EXPECT_FALSE(exporter.exported);
  request.resource.auxiliaryIdentity->lifetimeGeneration = 3;
  exporter.domain = ExternalImageDeviceDomainIdentity{20};
  auto result = importer.ImportSecondary(request);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  EXPECT_FALSE(result.imported);
  EXPECT_EQ(std::count(g_events.begin(), g_events.end(), Event::TEXTURE), 0);
  EXPECT_EQ(g_events.back(), Event::LIFETIME_RELEASE);
}

TEST_F(VaapiDmaBufFrameImporterTest, NativeSecondaryExportRejectsUnqualifiedFrameContext)
{
  CVaapiDmaBufExportAdapter exporter{VaapiApi()};
  CBackend backend;
  CDomain domain;
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};
  auto request = SecondaryRequest();
  ASSERT_TRUE(request.IsStructurallyValid());
  EXPECT_EQ(importer.CanImportSecondary(request), LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE);
  EXPECT_EQ(importer.ImportSecondary(request).status,
            LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  EXPECT_TRUE(g_events.empty());
}

namespace
{
// Only the native call boundary is mocked. Real FFmpeg refs exercise frame
// ownership through the same exporter as production, without a live VA display.
LibplaceboSecondaryContributorImportRequest NativeSecondaryRequest(bool cropped = false)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  if (!frame)
    return {};
  AVBufferRef* device = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_VAAPI);
  if (!device)
    return {};
  auto* hw = reinterpret_cast<AVHWDeviceContext*>(device->data);
  static_cast<AVVAAPIDeviceContext*>(hw->hwctx)->display = reinterpret_cast<VADisplay>(uintptr_t{1});
  frame->hw_frames_ctx = av_hwframe_ctx_alloc(device);
  av_buffer_unref(&device);
  if (!frame->hw_frames_ctx)
    return {};
  auto* frames = reinterpret_cast<AVHWFramesContext*>(frame->hw_frames_ctx->data);
  frames->format = AV_PIX_FMT_VAAPI;
  frames->sw_format = AV_PIX_FMT_P010;
  frames->width = frame->width = 16;
  frames->height = frame->height = 8;
  frame->format = AV_PIX_FMT_VAAPI;
  frame->crop_right = cropped ? 2 : 0;
  frame->buf[0] = av_buffer_alloc(1);
  if (!frame->buf[0])
    return {};
  frame->data[3] = reinterpret_cast<uint8_t*>(uintptr_t{7});
  auto created = SecondaryVideoContributorFrame::Create(
      {71, 5}, std::move(frame), {}, std::nullopt, 3);
  if (!created.IsCreated())
    return {};
  return {std::make_shared<const SecondaryVideoContributorFrame>(std::move(*created.contributor)),
          {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt,
           PresentationResourceLeaseIdentity{71, 3}}, Context(), MakeBackendSnapshot()};
}

VaapiDmaBufExportApi SecondaryVaapiApi()
{
  auto api = VaapiApi();
  api.secondaryDeviceIdentity = [](const AVBufferRef*) { return ExternalImageDeviceDomainIdentity{19}; };
  return api;
}
} // namespace

TEST_F(VaapiDmaBufFrameImporterTest, NativeSecondaryExportsExactP010AndRetainsSurface)
{
  ConfigureVaapiDescriptor(true);
  const int exportedFd = g_vaapi.descriptor.objects[0].fd;
  CVaapiDmaBufExportAdapter adapter{SecondaryVaapiApi()};
  auto request = NativeSecondaryRequest();
  ASSERT_TRUE(request.IsStructurallyValid());
  const auto* frame = request.contributor->GetDecodedFrame();
  ASSERT_NE(frame, nullptr);
  AVBufferRef* observer = av_buffer_ref(frame->buf[0]);
  ASSERT_NE(observer, nullptr);
  EXPECT_EQ(adapter.CanExportSecondary(*request.contributor), LibplaceboFrameImportAdmission::ACCEPTED);
  auto result = adapter.ExportSecondary(*request.contributor, request.resource);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  if (result.status != LibplaceboOperationStatus::SUCCESS)
  {
    av_buffer_unref(&observer);
    close(exportedFd);
    return;
  }
  ASSERT_TRUE(result.decodedImage);
  EXPECT_EQ(result.decodedImage->packing.sampleDepth, 10U);
  EXPECT_EQ(result.decodedImage->packing.storageDepth, 16U);
  EXPECT_EQ(result.decodedImage->packing.bitShift, 6U);
  EXPECT_EQ(result.decodedImage->planes.size(), 2U);
  EXPECT_EQ(result.decodeDeviceDomain, ExternalImageDeviceDomainIdentity{19});
  EXPECT_TRUE(result.readiness);
  EXPECT_EQ(g_events, std::vector<Event>({Event::EXPORT, Event::SYNC}));
  EXPECT_EQ(g_vaapi.acquired, 0);
  request.contributor.reset();
  EXPECT_EQ(av_buffer_get_ref_count(observer), 2);
  result.sourceLifetime.reset();
  EXPECT_EQ(av_buffer_get_ref_count(observer), 1);
  av_buffer_unref(&observer);
  result.descriptor.reset();
  EXPECT_EQ(fcntl(exportedFd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
}

TEST_F(VaapiDmaBufFrameImporterTest, NativeSecondaryRejectsCropAndExportPadding)
{
  CVaapiDmaBufExportAdapter adapter{SecondaryVaapiApi()};
  auto cropped = NativeSecondaryRequest(true);
  ASSERT_TRUE(cropped.IsStructurallyValid());
  EXPECT_EQ(adapter.CanExportSecondary(*cropped.contributor),
            LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE);
  EXPECT_TRUE(g_events.empty());
  ConfigureVaapiDescriptor(true);
  const int exportedFd = g_vaapi.descriptor.objects[0].fd;
  g_vaapi.descriptor.height = 16;
  auto request = NativeSecondaryRequest();
  ASSERT_TRUE(request.IsStructurallyValid());
  const auto result = adapter.ExportSecondary(*request.contributor, request.resource);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_TOPOLOGY);
  EXPECT_FALSE(result.sourceLifetime);
  EXPECT_EQ(g_events, std::vector<Event>({Event::EXPORT, Event::SYNC}));
  EXPECT_EQ(fcntl(exportedFd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
}

TEST_F(VaapiDmaBufFrameImporterTest, NativeSecondarySyncFailureRetiresExport)
{
  CVaapiDmaBufExportAdapter adapter{SecondaryVaapiApi()};
  ConfigureVaapiDescriptor(true);
  const int exportedFd = g_vaapi.descriptor.objects[0].fd;
  g_vaapi.syncStatus = VA_STATUS_ERROR_OPERATION_FAILED;
  auto request = NativeSecondaryRequest();
  ASSERT_TRUE(request.IsStructurallyValid());
  const auto result = adapter.ExportSecondary(*request.contributor, request.resource);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::EXTERNAL_SYNC_FAILED);
  EXPECT_FALSE(result.sourceLifetime);
  EXPECT_FALSE(result.readiness);
  EXPECT_EQ(g_events, std::vector<Event>({Event::EXPORT, Event::SYNC}));
  EXPECT_EQ(fcntl(exportedFd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
}

TEST_F(VaapiDmaBufFrameImporterTest, NativeSecondaryRejectsForeignDeviceOwner)
{
  CVaapiDmaBufExportAdapter adapter{VaapiApi()};
  auto request = NativeSecondaryRequest();
  ASSERT_TRUE(request.IsStructurallyValid());
  EXPECT_EQ(adapter.CanExportSecondary(*request.contributor),
            LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE);
  EXPECT_TRUE(g_events.empty());
}

TEST_F(VaapiDmaBufFrameImporterTest, NativeSecondaryImportRetiresExactFrameAndTextures)
{
  ConfigureVaapiDescriptor(true);
  CVaapiDmaBufExportAdapter exporter{SecondaryVaapiApi()};
  CBackend backend;
  CDomain domain;
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter(), contextObserver};
  auto request = NativeSecondaryRequest();
  ASSERT_TRUE(request.IsStructurallyValid());
  std::weak_ptr<const SecondaryVideoContributorFrame> owner = request.contributor;
  auto result = importer.ImportSecondary(request);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  EXPECT_EQ(result.imported->layout.bitShift, 6U);
  EXPECT_EQ(result.imported->planes.size(), 2U);
  request.contributor.reset();
  EXPECT_FALSE(owner.expired());
  EXPECT_EQ(importer.Retire(*result.imported, MakeBackendSnapshot(4)),
            LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_FALSE(owner.expired());
  EXPECT_EQ(importer.Retire(*result.imported, backend.snapshot), LibplaceboOperationStatus::SUCCESS);
  EXPECT_TRUE(owner.expired());
}
