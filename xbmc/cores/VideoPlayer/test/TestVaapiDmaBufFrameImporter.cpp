/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VAAPI.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoColorStateFFmpeg.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufExportAdapter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.h"

#include <array>
#include <cerrno>
#include <memory>
#include <vector>

#include <drm_fourcc.h>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>
#include <va/va_drmcommon.h>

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
  BLIT,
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
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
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

ExternalImageDescriptor Descriptor(bool p010 = false, bool sharedObject = true)
{
  const uint32_t sourceFormat = static_cast<uint32_t>(p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12);
  const uint64_t stride = p010 ? 32U : 16U;
  const uint8_t sampleDepth = p010 ? 10U : 8U;
  const uint8_t storageDepth = p010 ? 16U : 8U;
  const uint8_t bitShift = p010 ? 6U : 0U;
  ExternalImageDescriptor descriptor;
  descriptor.width = 16;
  descriptor.height = 8;
  descriptor.sourceFormat = {sourceFormat};
  const uint32_t objectCount = sharedObject ? 1 : 2;
  for (uint32_t index = 0; index < objectCount; ++index)
    descriptor.objects.emplace_back(ExternalImageHandle{dup(STDIN_FILENO)}, 4096,
                                    ExternalImageModifier::Explicit(DRM_FORMAT_MOD_LINEAR));
  descriptor.layers = {{0,
                        {p010 ? DRM_FORMAT_R16 : DRM_FORMAT_R8},
                        0,
                        0,
                        stride,
                        16,
                        8,
                        1,
                        {PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE},
                        sampleDepth,
                        storageDepth,
                        bitShift},
                       {1,
                        {p010 ? DRM_FORMAT_GR1616 : DRM_FORMAT_GR88},
                        sharedObject ? 0U : 1U,
                        0,
                        stride,
                        8,
                        4,
                        2,
                        {PL_CHANNEL_CB, PL_CHANNEL_CR, PL_CHANNEL_NONE, PL_CHANNEL_NONE},
                        sampleDepth,
                        storageDepth,
                        bitShift}};
  return descriptor;
}

LibplaceboImportedResourceLayout Layout(bool p010 = false)
{
  const uint8_t sampleDepth = p010 ? 10U : 8U;
  const uint8_t storageDepth = p010 ? 16U : 8U;
  const uint8_t bitShift = p010 ? 6U : 0U;
  return {VideoSourceLayoutKind::HARDWARE_PLANES,
          16,
          8,
          sampleDepth,
          storageDepth,
          bitShift,
          {{0, 16, 8, 1, {PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}},
           {1, 8, 4, 2, {PL_CHANNEL_CB, PL_CHANNEL_CR, PL_CHANNEL_NONE, PL_CHANNEL_NONE}}}};
}

VideoSourceLayout VaapiLayout(bool p010 = false)
{
  auto source =
      KODI::VIDEO::BuildUnknownVideoSourceColorState(
          16,
          8,
          16,
          8,
          p010 ? AV_PIX_FMT_P010 : AV_PIX_FMT_NV12);

  source.layout.kind =
      VideoSourceLayoutKind::HARDWARE_PLANES;

  return source.layout;
}

void ConfigureVaapiDescriptor(bool p010 = false, bool sharedObject = true)
{
  g_vaapi = {};
  auto& descriptor = g_vaapi.descriptor;
  descriptor.fourcc = p010 ? VA_FOURCC_P010 : VA_FOURCC_NV12;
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
  descriptor.layers[0].drm_format = p010 ? DRM_FORMAT_R16 : DRM_FORMAT_R8;
  descriptor.layers[0].num_planes = 1;
  descriptor.layers[0].object_index[0] = 0;
  descriptor.layers[0].pitch[0] = p010 ? 32 : 16;
  descriptor.layers[1].drm_format = p010 ? DRM_FORMAT_GR1616 : DRM_FORMAT_GR88;
  descriptor.layers[1].num_planes = 1;
  descriptor.layers[1].object_index[0] = sharedObject ? 0 : 1;
  descriptor.layers[1].pitch[0] = p010 ? 32 : 16;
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
  bool sharedObject{true};
  bool exported{};

  LibplaceboFrameImportAdmission CanExport(const CVideoBuffer*,
                                           const VideoSourceLayout&) const override
  {
    return admission;
  }
  VaapiDmaBufExportResult Export(CVideoBuffer&, const VideoSourceLayout&) override
  {
    exported = true;
    g_events.emplace_back(Event::EXPORT);
    if (admission != LibplaceboFrameImportAdmission::ACCEPTED)
      return {LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE,
              std::nullopt,
              std::nullopt,
              {},
              {},
              {}};
    return {LibplaceboOperationStatus::SUCCESS, Descriptor(p010, sharedObject), Layout(p010),
            domain, std::make_unique<CTrackingLifetime>(), {}};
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

void BlitTexture(pl_gpu, const pl_tex_blit_params*)
{
  g_events.emplace_back(Event::BLIT);
}

LibplaceboFrameImportRequest Request(VideoPicture& picture)
{
  return {&picture, PresentationResourceLease::Primary({1, 2}), Context(), MakeBackendSnapshot()};
}

COpenGLLibplaceboDmaBufImporter DirectImporter()
{
  return COpenGLLibplaceboDmaBufImporter{
      LibplaceboDmaBufImportApi{FindFourcc, HasModifier, CreateTexture, DestroyTexture,
                                  BlitTexture}};
}

class VaapiDmaBufFrameImporterTest : public testing::Test
{
protected:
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
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter()};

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
    AdapterDerivesLayerSemanticsFromQualifiedSourceTopology)
{
  for (const bool p010 : {false, true})
  {
    ConfigureVaapiDescriptor(p010, false);

    VAAPI::CVaapiRenderPicture picture{8};
    ConfigureVaapiPicture(picture, p010);

    const VideoSourceLayout layout =
        VaapiLayout(p010);

    ASSERT_TRUE(layout.IsStructurallyValid());
    ASSERT_TRUE(layout.packing.IsStructurallyValid());
    ASSERT_TRUE(layout.pixelStructure.IsSpecified());
    ASSERT_TRUE(
        layout.pixelStructure.IsStructurallyValid());

    CVaapiDmaBufExportAdapter adapter{VaapiApi()};

    auto result =
        adapter.Export(picture, layout);

    ASSERT_EQ(
        result.status,
        LibplaceboOperationStatus::SUCCESS);

    ASSERT_TRUE(result.descriptor.has_value());
    ASSERT_TRUE(result.layout.has_value());

    ASSERT_EQ(
        result.descriptor->layers.size(),
        layout.pixelStructure.planeCount);

    ASSERT_EQ(
        result.layout->planes.size(),
        layout.pixelStructure.planeCount);

    EXPECT_EQ(
        result.layout->sampleDepth,
        layout.packing.sampleDepth);
    EXPECT_EQ(
        result.layout->storageDepth,
        layout.packing.storageDepth);
    EXPECT_EQ(
        result.layout->bitShift,
        layout.packing.bitShift);

    for (uint8_t plane = 0;
         plane < layout.pixelStructure.planeCount;
         ++plane)
    {
      const auto& sourcePlane =
          layout.pixelStructure.planes[plane];

      const uint32_t width =
          (layout.decodedWidth +
           (uint32_t{1} << sourcePlane.widthShift) -
           1U) >>
          sourcePlane.widthShift;

      const uint32_t height =
          (layout.decodedHeight +
           (uint32_t{1} << sourcePlane.heightShift) -
           1U) >>
          sourcePlane.heightShift;

      const auto& external =
          result.descriptor->layers[plane];

      const auto& imported =
          result.layout->planes[plane];

      EXPECT_EQ(external.planeIndex, plane);
      EXPECT_EQ(
          external.width,
          width);
      EXPECT_EQ(
          external.height,
          height);
      EXPECT_EQ(
          external.componentCount,
          sourcePlane.componentCount);

      EXPECT_EQ(
          external.sampleDepth,
          layout.packing.sampleDepth);
      EXPECT_EQ(
          external.storageDepth,
          layout.packing.storageDepth);
      EXPECT_EQ(
          external.bitShift,
          layout.packing.bitShift);

      EXPECT_EQ(imported.planeIndex, plane);
      EXPECT_EQ(imported.width, width);
      EXPECT_EQ(imported.height, height);
      EXPECT_EQ(
          imported.componentCount,
          sourcePlane.componentCount);

      EXPECT_EQ(
          imported.componentMapping,
          external.componentMapping);
    }

    // Current NV12/P0xx source topology is Y + interleaved CbCr.
    ASSERT_EQ(result.descriptor->layers.size(), 2U);

    EXPECT_EQ(
        result.descriptor->layers[0]
            .componentMapping[0],
        PL_CHANNEL_Y);

    EXPECT_EQ(
        result.descriptor->layers[1]
            .componentMapping[0],
        PL_CHANNEL_CB);

    EXPECT_EQ(
        result.descriptor->layers[1]
            .componentMapping[1],
        PL_CHANNEL_CR);

    // Physical DRM facts remain sourced from VA export.
    EXPECT_EQ(
        result.descriptor->layers[0].format.value,
        g_vaapi.descriptor.layers[0].drm_format);

    EXPECT_EQ(
        result.descriptor->layers[1].format.value,
        g_vaapi.descriptor.layers[1].drm_format);

    EXPECT_EQ(
        result.descriptor->layers[0].objectIndex,
        g_vaapi.descriptor.layers[0]
            .object_index[0]);

    EXPECT_EQ(
        result.descriptor->layers[1].objectIndex,
        g_vaapi.descriptor.layers[1]
            .object_index[0]);

    EXPECT_EQ(
        result.descriptor->layers[0].offset,
        g_vaapi.descriptor.layers[0].offset[0]);

    EXPECT_EQ(
        result.descriptor->layers[1].stride,
        g_vaapi.descriptor.layers[1].pitch[0]);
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
  EXPECT_FALSE(result.layout.has_value());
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
  EXPECT_EQ(result.descriptor->layers[0].sampleDepth, 10U);
  EXPECT_EQ(result.descriptor->layers[1].storageDepth, 16U);
  EXPECT_EQ(result.descriptor->layers[0].bitShift, 6U);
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
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter()};

  {
    const auto result = importer.Import(Request(picture));
    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(result.imported.has_value());
    EXPECT_TRUE(result.imported->HasImportedSourceLifetime());
    EXPECT_EQ(result.imported->planes.size(), 2U);
    EXPECT_EQ(g_events,
              std::vector<Event>({Event::EXPORT, Event::LEASE,
                                  Event::TEXTURE, Event::TEXTURE, Event::BLIT,
                                  Event::TEXTURE, Event::TEXTURE, Event::BLIT}));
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
    CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter()};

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
  CVaapiDmaBufFrameImporter importer{backend, domain, exporter, DirectImporter()};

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
                                                  DirectImporter()};
  EXPECT_EQ(missingDecodeImporter.Import(Request(picture)).status,
            LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  EXPECT_EQ(g_events.back(), Event::LIFETIME_RELEASE);

  g_events.clear();
  CExporter validDecode;
  CDomain missingImport;
  missingImport.domain = {};
  CVaapiDmaBufFrameImporter missingImportImporter{backend, missingImport, validDecode,
                                                  DirectImporter()};
  EXPECT_EQ(missingImportImporter.Import(Request(picture)).status,
            LibplaceboOperationStatus::INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN);
  EXPECT_EQ(g_events, std::vector<Event>({Event::EXPORT, Event::LEASE, Event::LIFETIME_RELEASE}));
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
