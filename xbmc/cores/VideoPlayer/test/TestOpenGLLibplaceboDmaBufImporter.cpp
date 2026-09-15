/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboDmaBufImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererSlots.h"

#include <array>
#include <cerrno>
#include <vector>
#include <utility>

#include <fcntl.h>
#include <gtest/gtest.h>
#include <unistd.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
constexpr uint32_t DRM_R8 = 0x20203852;
constexpr uint32_t DRM_GR88 = 0x38385247;
constexpr uint32_t DRM_R16 = 0x20363152;
constexpr uint32_t DRM_GR1616 = 0x32335247;

struct Observation
{
  std::vector<pl_tex_params> creates;
  std::vector<pl_tex> destroys;
  std::vector<std::pair<pl_tex, pl_tex>> blits;
  std::vector<LibplaceboStagingCopyState> stagingStatesAtBlit;
  int failCreate{};
  bool sampleable{true};
  bool modifierSupported{true};
};

Observation g_observation;
LibplaceboImportedResourceBundle* g_importedDuringBlit{};
int g_gpu;
int g_textures[8];
pl_fmt_t g_formats[4]{};

pl_gpu Gpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpu);
}

pl_fmt FindFourcc(pl_gpu, uint32_t fourcc)
{
  for (auto& format : g_formats)
  {
    if (format.fourcc == fourcc)
      return &format;
  }
  return nullptr;
}

bool HasModifier(pl_fmt, uint64_t)
{
  return g_observation.modifierSupported;
}

pl_tex CreateTexture(pl_gpu, const pl_tex_params* params)
{
  g_observation.creates.push_back(*params);
  const int call = static_cast<int>(g_observation.creates.size());
  if (g_observation.failCreate == call)
    return nullptr;
  return reinterpret_cast<pl_tex>(&g_textures[call - 1]);
}

void DestroyTexture(pl_gpu, pl_tex* texture)
{
  g_observation.destroys.push_back(*texture);
  *texture = nullptr;
}

void BlitTexture(pl_gpu, const pl_tex_blit_params* params)
{
  if (g_importedDuringBlit)
    g_observation.stagingStatesAtBlit.push_back(g_importedDuringBlit->stagingCopyState);
  g_observation.blits.emplace_back(params->src, params->dst);
}

LibplaceboDmaBufImportApi Api()
{
  return {FindFourcc, HasModifier, CreateTexture, DestroyTexture, BlitTexture};
}

GraphicsExecutionContextIdentity Context(uint64_t generation = 9)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

LibplaceboBackendSnapshot Backend(uint64_t generation = 9)
{
  return {reinterpret_cast<pl_log>(uintptr_t{1}),
          Gpu(),
          Context(generation),
          {true, false, true, PL_MAX_PLANES, true, true},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation}};
}


ExternalImageLayerDescriptor Layer(
    uint32_t index,
    uint32_t object,
    uint32_t format,
    uint64_t stride)
{
  ExternalImageLayerDescriptor layer;

  layer.planeIndex = index;
  layer.objectIndex = object;
  layer.format = {format};
  layer.stride = stride;

  return layer;
}

ExternalImageDescriptor Descriptor(bool p010 = false, bool separateObjects = false)
{
  ExternalImageDescriptor descriptor;
  descriptor.width = 16;
  descriptor.height = 8;
  descriptor.sourceFormat = {p010 ? 0x30313050U : 0x3231564eU};
  descriptor.objects.emplace_back(ExternalImageHandle{dup(STDIN_FILENO)}, 4096,
                                  ExternalImageModifier::Explicit(0));
  if (separateObjects)
    descriptor.objects.emplace_back(ExternalImageHandle{dup(STDIN_FILENO)}, 4096,
                                    ExternalImageModifier::Explicit(0));
  descriptor.layers.push_back(
      Layer(
          0,
          0,
          p010 ? DRM_R16 : DRM_R8,
          p010 ? 32U : 16U));
  descriptor.layers.push_back(Layer(
          1,
          separateObjects ? 1U : 0U,
          p010 ? DRM_GR1616 : DRM_GR88,
          p010 ? 32U : 16U));
  return descriptor;
}


KODI::VIDEO::VideoDecodedImageDescription
Description(
    bool p010 = false)
{
  const uint8_t sampleDepth =
      p010 ? 10U : 8U;

  const uint8_t storageDepth =
      p010 ? 16U : 8U;

  const uint8_t bitShift =
      p010 ? 6U : 0U;

  KODI::VIDEO::VideoDecodedImageDescription
      decoded;

  decoded.sourceLayoutKind =
      VideoSourceLayoutKind::
          HARDWARE_PLANES;

  decoded.organization =
      VideoSourcePixelOrganization::YUV;

  decoded.chromaSubsampling = {
      true,
      1,
      1};

  decoded.decodedWidth =
      16;

  decoded.decodedHeight =
      8;

  decoded.packing = {
      sampleDepth,
      storageDepth,
      bitShift,
      bitShift == 0
          ? VideoSamplePacking::LSB_ALIGNED
          : VideoSamplePacking::MSB_ALIGNED};

  KODI::VIDEO::
      VideoDecodedImagePlaneDescription y;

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
      p010 ? 2U : 1U};

  KODI::VIDEO::
      VideoDecodedImagePlaneDescription uv;

  uv.planeIndex = 1;
  uv.width = 8;
  uv.height = 4;
  uv.componentCount = 2;

  uv.components[0] = {
      VideoSourceComponentSemantic::
          CHROMA_BLUE,
      1,
      sampleDepth,
      bitShift,
      0,
      p010 ? 4U : 2U};

  uv.components[1] = {
      VideoSourceComponentSemantic::
          CHROMA_RED,
      1,
      sampleDepth,
      bitShift,
      p010 ? 2U : 1U,
      p010 ? 4U : 2U};

  decoded.planes = {
      y,
      uv};

  return decoded;
}

LibplaceboDmaBufImportRequest Request(ExternalImageDescriptor& descriptor,
                                      bool p010 = false,
                                      uint64_t generation = 9)
{
  const auto backend = Backend(generation);
  return {&descriptor,
          PresentationResourceLease::Primary({3, 7}),
          Context(generation),
          backend,
          {Context(generation), backend.executionDomain, LibplaceboExecutionLeaseStatus::ACCEPTED},
          {7},
          Description(p010),
          {Context(generation), true},
          {1, 17},
          ProducerReadinessEvidence::ProducerSynchronized(
              PresentationResourceLease::Primary({3, 7}), Context(generation).physicalDevice,
              {1, 17})};
}

class OpenGLLibplaceboDmaBufImporterTest : public testing::Test
{
protected:
  void SetUp() override
  {
    g_observation = {};
    g_importedDuringBlit = nullptr;
    for (auto& format : g_formats)
      format = {};
    g_formats[0].fourcc = DRM_R8;
    g_formats[1].fourcc = DRM_GR88;
    g_formats[2].fourcc = DRM_R16;
    g_formats[3].fourcc = DRM_GR1616;


    for (auto& format : g_formats)
      format.caps = static_cast<pl_fmt_caps>(
          PL_FMT_CAP_SAMPLEABLE | PL_FMT_CAP_BLITTABLE);
  }
};

class CExternalImporterAdapter final : public ILibplaceboFrameImporter
{
public:
  explicit CExternalImporterAdapter(COpenGLLibplaceboDmaBufImporter& importer)
    : m_importer(importer)
  {
  }

  LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::EXTERNAL_IMAGE;
  }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot& backend) override
  {
    return m_importer.Retire(imported, backend);
  }

private:
  COpenGLLibplaceboDmaBufImporter& m_importer;
};
} // namespace


TEST(
    LibplaceboDmaBufNeutralTranslationTest,
    MapsNeutralYuvOnlyAtLibplaceboConsumerBoundary)
{
  const auto decoded =
      Description(false);

  ASSERT_TRUE(
      decoded.IsStructurallyValid());

  const auto realized =
      DescribeLibplaceboImportedResourceLayout(
          decoded);

  ASSERT_TRUE(
      realized.has_value());

  ASSERT_EQ(
      realized->planes.size(),
      2U);

  EXPECT_EQ(
      realized->planes[0]
          .componentMapping[0],
      PL_CHANNEL_Y);

  EXPECT_EQ(
      realized->planes[1]
          .componentMapping[0],
      PL_CHANNEL_CB);

  EXPECT_EQ(
      realized->planes[1]
          .componentMapping[1],
      PL_CHANNEL_CR);
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, Nv12StagesTwoPlanesBeforePublishingOwnedTextures)
{
  auto descriptor = Descriptor();
  COpenGLLibplaceboDmaBufImporter importer{Api()};

  auto result = importer.Import(Request(descriptor));
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());
  ASSERT_EQ(result.imported->planes.size(), 2U);

  ASSERT_EQ(g_observation.creates.size(), 4U);
  EXPECT_EQ(result.imported->stagingCopyState, LibplaceboStagingCopyState::PREPARED);
  ASSERT_EQ(result.imported->stagingSources.size(), 2U);
  EXPECT_TRUE(g_observation.blits.empty());
  EXPECT_TRUE(g_observation.destroys.empty());

  EXPECT_EQ(g_observation.creates[0].import_handle, PL_HANDLE_DMA_BUF);
  EXPECT_TRUE(g_observation.creates[0].sampleable);
  EXPECT_TRUE(g_observation.creates[0].blit_src);
  EXPECT_EQ(g_observation.creates[0].shared_mem.stride_w, descriptor.layers[0].stride);
  EXPECT_EQ(g_observation.creates[0].shared_mem.handle.fd, descriptor.objects[0].handle.Get());
  EXPECT_TRUE(g_observation.creates[1].sampleable);
  EXPECT_TRUE(g_observation.creates[1].blit_dst);

  EXPECT_EQ(g_observation.creates[2].import_handle, PL_HANDLE_DMA_BUF);
  EXPECT_TRUE(g_observation.creates[2].sampleable);
  EXPECT_TRUE(g_observation.creates[2].blit_src);
  EXPECT_EQ(g_observation.creates[2].shared_mem.stride_w, descriptor.layers[1].stride);
  EXPECT_EQ(g_observation.creates[2].shared_mem.handle.fd, descriptor.objects[0].handle.Get());
  EXPECT_TRUE(g_observation.creates[3].sampleable);
  EXPECT_TRUE(g_observation.creates[3].blit_dst);

  EXPECT_EQ(result.imported->planes[0].texture, reinterpret_cast<pl_tex>(&g_textures[1]));
  EXPECT_EQ(result.imported->planes[0].plane.texture,
            reinterpret_cast<pl_tex>(&g_textures[1]));
  EXPECT_EQ(result.imported->planes[1].texture, reinterpret_cast<pl_tex>(&g_textures[3]));
  EXPECT_EQ(result.imported->planes[1].plane.texture,
            reinterpret_cast<pl_tex>(&g_textures[3]));
  EXPECT_EQ(result.imported->planes[0].plane.components, 1);
  EXPECT_EQ(result.imported->planes[1].plane.components, 2);

  const auto issue = importer.IssueStagingCopies(*result.imported, Backend());
  ASSERT_EQ(issue.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_TRUE(issue.issueOccurred);
  EXPECT_EQ(result.imported->stagingCopyState, LibplaceboStagingCopyState::ISSUED_UNTRACKED);
  ASSERT_EQ(g_observation.blits.size(), 2U);
  EXPECT_EQ(g_observation.blits[0].first, reinterpret_cast<pl_tex>(&g_textures[0]));
  EXPECT_EQ(g_observation.blits[0].second, reinterpret_cast<pl_tex>(&g_textures[1]));
  EXPECT_EQ(g_observation.blits[1].first, reinterpret_cast<pl_tex>(&g_textures[2]));
  EXPECT_EQ(g_observation.blits[1].second, reinterpret_cast<pl_tex>(&g_textures[3]));
  EXPECT_TRUE(g_observation.destroys.empty());
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, P010StagesExactStorageAndShift)
{
  auto descriptor = Descriptor(true);
  COpenGLLibplaceboDmaBufImporter importer{Api()};

  auto result = importer.Import(Request(descriptor, true));
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());
  EXPECT_EQ(result.imported->stagingCopyState, LibplaceboStagingCopyState::PREPARED);
  EXPECT_EQ(result.imported->layout.sampleDepth, 10);
  EXPECT_EQ(result.imported->layout.storageDepth, 16);
  EXPECT_EQ(result.imported->layout.bitShift, 6);

  ASSERT_EQ(g_observation.creates.size(), 4U);
  EXPECT_TRUE(g_observation.blits.empty());
  EXPECT_EQ(g_observation.creates[0].shared_mem.stride_w, 32U);
  EXPECT_EQ(g_observation.creates[2].shared_mem.stride_w, 32U);
  EXPECT_EQ(g_observation.creates[0].format->fourcc, DRM_R16);
  EXPECT_EQ(g_observation.creates[1].format->fourcc, DRM_R16);
  EXPECT_EQ(g_observation.creates[2].format->fourcc, DRM_GR1616);
  EXPECT_EQ(g_observation.creates[3].format->fourcc, DRM_GR1616);

  const auto issue = importer.IssueStagingCopies(*result.imported, Backend());
  ASSERT_EQ(issue.status, LibplaceboOperationStatus::SUCCESS);
  EXPECT_TRUE(issue.issueOccurred);
  EXPECT_EQ(result.imported->stagingCopyState, LibplaceboStagingCopyState::ISSUED_UNTRACKED);
  EXPECT_EQ(g_observation.blits.size(), 2U);
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, ImporterMarksIssuedBeforeFirstBlit)
{
  auto descriptor = Descriptor();
  COpenGLLibplaceboDmaBufImporter importer{Api()};
  auto result = importer.Import(Request(descriptor));
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());
  EXPECT_EQ(result.imported->stagingCopyState, LibplaceboStagingCopyState::PREPARED);

  g_importedDuringBlit = &*result.imported;
  const auto issue = importer.IssueStagingCopies(*result.imported, Backend());
  g_importedDuringBlit = nullptr;

  ASSERT_EQ(issue.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(issue.issueOccurred);
  EXPECT_EQ(g_observation.stagingStatesAtBlit,
            std::vector<LibplaceboStagingCopyState>(
                2, LibplaceboStagingCopyState::ISSUED_UNTRACKED));
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, FourccModifierAndImplicitModifierRejectBeforeCreate)
{
  auto descriptor = Descriptor();
  COpenGLLibplaceboDmaBufImporter importer{Api()};
  descriptor.layers[0].format = {0xdeadbeef};
  EXPECT_EQ(importer.Import(Request(descriptor)).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_FOURCC);
  EXPECT_TRUE(g_observation.creates.empty());

  descriptor = Descriptor();
  descriptor.objects[0].modifier = ExternalImageModifier::ImplicitOrUnknown();
  EXPECT_EQ(importer.Import(Request(descriptor)).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_MODIFIER);
  EXPECT_TRUE(g_observation.creates.empty());

  descriptor = Descriptor();
  g_observation.modifierSupported = false;
  EXPECT_EQ(importer.Import(Request(descriptor)).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_MODIFIER);
  EXPECT_TRUE(g_observation.creates.empty());
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, BlitCapabilityIsRequiredBeforeCreate)
{
  auto descriptor = Descriptor();
  g_formats[0].caps = PL_FMT_CAP_SAMPLEABLE;
  COpenGLLibplaceboDmaBufImporter importer{Api()};

  EXPECT_EQ(importer.Import(Request(descriptor)).status,
            LibplaceboOperationStatus::UNSUPPORTED_EXTERNAL_FOURCC);
  EXPECT_TRUE(g_observation.creates.empty());
  EXPECT_TRUE(g_observation.blits.empty());
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, OwnedStagingCreateFailureRetiresExternalImmediately)
{
  auto descriptor = Descriptor();
  g_observation.failCreate = 2;
  COpenGLLibplaceboDmaBufImporter importer{Api()};

  EXPECT_EQ(importer.Import(Request(descriptor)).status,
            LibplaceboOperationStatus::BACKEND_ERROR);

  ASSERT_EQ(g_observation.creates.size(), 2U);
  EXPECT_TRUE(g_observation.blits.empty());
  ASSERT_EQ(g_observation.destroys.size(), 1U);
  EXPECT_EQ(g_observation.destroys.front(),
            reinterpret_cast<pl_tex>(&g_textures[0]));
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, PublicationFailureRollsBackPreparedImportWithoutBlit)
{
  auto descriptor = Descriptor();
  COpenGLLibplaceboDmaBufImporter importer{Api()};
  auto request = Request(descriptor);
  auto result = importer.Import(request);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());

  CLibplaceboRendererSlots slots(1);
  CExternalImporterAdapter importerAdapter{importer};
  EXPECT_EQ(slots.AttachImportedResource({0, 1}, request.resource, Context(), *result.imported,
                                         importerAdapter, Backend()),
            RendererSlotImportStatus::STALE_SLOT);
  EXPECT_TRUE(g_observation.blits.empty());
  ASSERT_EQ(g_observation.destroys.size(), 4U);
  EXPECT_EQ(g_observation.destroys[0], reinterpret_cast<pl_tex>(&g_textures[0]));
  EXPECT_EQ(g_observation.destroys[1], reinterpret_cast<pl_tex>(&g_textures[2]));
  EXPECT_EQ(g_observation.destroys[2], reinterpret_cast<pl_tex>(&g_textures[1]));
  EXPECT_EQ(g_observation.destroys[3], reinterpret_cast<pl_tex>(&g_textures[3]));
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, SecondPlaneExternalFailureRollsBackPublishedOwnedPlane)
{
  auto descriptor = Descriptor(false, true);
  const int firstFd = descriptor.objects[0].handle.Get();
  const int secondFd = descriptor.objects[1].handle.Get();
  g_observation.failCreate = 3;
  COpenGLLibplaceboDmaBufImporter importer{Api()};

  EXPECT_EQ(importer.Import(Request(descriptor)).status,
            LibplaceboOperationStatus::EXTERNAL_TEXTURE_IMPORT_FAILED);

  ASSERT_EQ(g_observation.creates.size(), 3U);
  EXPECT_TRUE(g_observation.blits.empty());
  ASSERT_EQ(g_observation.destroys.size(), 2U);
  EXPECT_EQ(g_observation.destroys[0], reinterpret_cast<pl_tex>(&g_textures[0]));
  EXPECT_EQ(g_observation.destroys[1], reinterpret_cast<pl_tex>(&g_textures[1]));
  EXPECT_NE(fcntl(firstFd, F_GETFD), -1);
  EXPECT_NE(fcntl(secondFd, F_GETFD), -1);
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, SuccessfulStagingDoesNotTakeDescriptorFdOwnership)
{
  COpenGLLibplaceboDmaBufImporter importer{Api()};
  int fd{};
  {
    auto descriptor = Descriptor();
    fd = descriptor.objects[0].handle.Get();
    auto result = importer.Import(Request(descriptor));
    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    EXPECT_NE(fcntl(fd, F_GETFD), -1);
    ASSERT_TRUE(result.imported.has_value());
    EXPECT_EQ(result.imported->planes.size(), 2U);
    ASSERT_EQ(importer.IssueStagingCopies(*result.imported, Backend()).status,
              LibplaceboOperationStatus::SUCCESS);
    ASSERT_EQ(importer.Retire(*result.imported, Backend()),
              LibplaceboOperationStatus::SUCCESS);
  }
  errno = 0;
  EXPECT_EQ(fcntl(fd, F_GETFD), -1);
  EXPECT_EQ(errno, EBADF);
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, RetireUsesOnlyExactOriginalContextForOwnedPlanes)
{
  auto descriptor = Descriptor();
  COpenGLLibplaceboDmaBufImporter importer{Api()};
  auto result = importer.Import(Request(descriptor));
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());

  EXPECT_TRUE(g_observation.blits.empty());
  EXPECT_TRUE(g_observation.destroys.empty());
  ASSERT_EQ(importer.IssueStagingCopies(*result.imported, Backend()).status,
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_TRUE(g_observation.destroys.empty());

  EXPECT_EQ(importer.Retire(*result.imported, Backend(10)),
            LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_TRUE(g_observation.destroys.empty());

  EXPECT_EQ(importer.Retire(*result.imported, Backend()),
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_observation.destroys.size(), 4U);
  EXPECT_EQ(g_observation.destroys[0], reinterpret_cast<pl_tex>(&g_textures[0]));
  EXPECT_EQ(g_observation.destroys[1], reinterpret_cast<pl_tex>(&g_textures[2]));
  EXPECT_EQ(g_observation.destroys[2], reinterpret_cast<pl_tex>(&g_textures[1]));
  EXPECT_EQ(g_observation.destroys[3], reinterpret_cast<pl_tex>(&g_textures[3]));
  EXPECT_EQ(importer.Retire(*result.imported, Backend()),
            LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(g_observation.destroys.size(), 4U);
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, StaleContextBeforeIssueDoesNotBlitOrDestroy)
{
  auto descriptor = Descriptor();
  COpenGLLibplaceboDmaBufImporter importer{Api()};
  auto result = importer.Import(Request(descriptor));
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());

  EXPECT_EQ(importer.IssueStagingCopies(*result.imported, Backend(10)).status,
            LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_EQ(result.imported->stagingCopyState, LibplaceboStagingCopyState::PREPARED);
  EXPECT_TRUE(g_observation.blits.empty());
  EXPECT_TRUE(g_observation.destroys.empty());
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, CapabilityAndContextAdmissionFailClosedBeforeCreate)
{
  auto descriptor = Descriptor();
  COpenGLLibplaceboDmaBufImporter importer{Api()};
  auto request = Request(descriptor);
  request.backend.capabilities.dmaBufTextureImport = false;
  EXPECT_EQ(importer.Import(request).status,
            LibplaceboOperationStatus::EXTERNAL_IMPORT_UNAVAILABLE);

  request = Request(descriptor);
  request.executionLease.executionContext = Context(10);
  EXPECT_EQ(importer.Import(request).status, LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_TRUE(g_observation.creates.empty());
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, ExactExportIdentityAndReadinessAreBoundToRequest)
{
  auto descriptor = Descriptor();

  auto request = Request(descriptor);
  ASSERT_TRUE(request.IsStructurallyValid());
  ASSERT_TRUE(request.exportIdentity.IsValid());
  ASSERT_TRUE(request.readiness->IsStructurallyValid());

  request.exportIdentity = {41, 17};
  ASSERT_TRUE(request.exportIdentity.IsValid());
  EXPECT_EQ(request.exportIdentity.sequence, 41U);
  EXPECT_EQ(request.exportIdentity.sourceResourceId, 17U);
  EXPECT_TRUE(request.IsStructurallyValid());
}

TEST_F(OpenGLLibplaceboDmaBufImporterTest, MissingProducerReadinessFailsClosed)
{
  auto descriptor = Descriptor();
  COpenGLLibplaceboDmaBufImporter importer{Api()};
  auto request = Request(descriptor);
  request.readiness.reset();
  EXPECT_EQ(importer.CanImport(request), LibplaceboOperationStatus::EXTERNAL_SYNC_FAILED);
}
