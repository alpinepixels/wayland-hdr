/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/RendererSlots.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.h"

extern "C"
{
#include <libavutil/pixdesc.h>
}

#include <array>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
struct UploadObservation
{
  int findCalls{};
  int uploadCalls{};
  int destroyCalls{};
  int failUploadAt{};
  bool leaveTextureOnFailure{};
  int freshAllocations{};
  int backingRecreations{};
  int exactReuse{};
  std::vector<pl_plane_data> uploads;
  std::vector<pl_tex> inputTextures;
  std::vector<pl_tex> destroyed;
  std::unordered_map<pl_tex, SoftwareTextureCompatibilityKey> allocations;
} g_upload;

pl_fmt_t g_lumaFormat{};
pl_fmt_t g_chromaFormat{};
pl_fmt_t g_wideLumaFormat{};

pl_fmt FormatForData(const pl_plane_data* data)
{
  int components = 0;
  for (const auto size : data->component_size)
    components += size != 0;
  if (components > 1)
    return &g_chromaFormat;
  if (data->component_size[0] > 8)
    return &g_wideLumaFormat;
  return &g_lumaFormat;
}

SoftwareTextureCompatibilityKey KeyForData(const pl_plane_data* data)
{
  return {data->width, data->height, FormatForData(data)};
}

pl_fmt FakeFindFormat(pl_gpu, int mapping[4], const pl_plane_data* data)
{
  ++g_upload.findCalls;
  for (int component = 0; component < 4; ++component)
    mapping[component] =
        data->component_size[component] != 0 ? data->component_map[component] : PL_CHANNEL_NONE;
  g_lumaFormat.name = "fake-luma";
  g_chromaFormat.name = "fake-chroma";
  g_wideLumaFormat.name = "fake-wide-luma";
  return FormatForData(data);
}

bool FakeUpload(pl_gpu, pl_plane* plane, pl_tex* texture, const pl_plane_data* data)
{
  ++g_upload.uploadCalls;
  g_upload.uploads.push_back(*data);
  g_upload.inputTextures.push_back(*texture);
  const auto requested = KeyForData(data);
  if (*texture == nullptr)
  {
    *texture = reinterpret_cast<pl_tex>(static_cast<uintptr_t>(100 + g_upload.uploadCalls));
    g_upload.allocations.emplace(*texture, requested);
    ++g_upload.freshAllocations;
  }
  else
  {
    const auto allocation = g_upload.allocations.find(*texture);
    if (allocation != g_upload.allocations.end() && allocation->second == requested)
    {
      ++g_upload.exactReuse;
    }
    else
    {
      ++g_upload.backingRecreations;
      g_upload.allocations.erase(*texture);
      g_upload.destroyed.push_back(*texture);
      ++g_upload.destroyCalls;
      *texture = reinterpret_cast<pl_tex>(static_cast<uintptr_t>(100 + g_upload.uploadCalls));
      g_upload.allocations.emplace(*texture, requested);
    }
  }
  plane->texture = *texture;
  for (int component = 0; component < 4; ++component)
  {
    if (data->component_size[component] == 0)
      continue;
    plane->component_mapping[plane->components++] = data->component_map[component];
  }
  if (g_upload.failUploadAt == g_upload.uploadCalls)
  {
    if (!g_upload.leaveTextureOnFailure)
    {
      g_upload.allocations.erase(*texture);
      g_upload.destroyed.push_back(*texture);
      ++g_upload.destroyCalls;
      *texture = nullptr;
    }
    return false;
  }
  return true;
}

void FakeDestroy(pl_gpu, pl_tex* texture)
{
  ++g_upload.destroyCalls;
  g_upload.destroyed.push_back(*texture);
  g_upload.allocations.erase(*texture);
  *texture = nullptr;
}

LibplaceboUploadApi UploadApi()
{
  return {FakeFindFormat, FakeUpload, FakeDestroy};
}

GraphicsExecutionContextIdentity Context(uint64_t generation = 7)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

LibplaceboBackendSnapshot Backend(uint64_t generation = 7)
{
  return {reinterpret_cast<pl_log>(uintptr_t{1}),
          reinterpret_cast<pl_gpu>(uintptr_t{2}),
          Context(generation),
          {},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation}};
}

class CTestPool final : public IVideoBufferPool
{
public:
  CVideoBuffer* Get() override { return nullptr; }
  void Return(int) override { ++returns; }
  int returns{};
};

class CTestVideoBuffer final : public CVideoBuffer
{
public:
  explicit CTestVideoBuffer(std::shared_ptr<CTestPool> pool) : CVideoBuffer(12)
  {
    Acquire(std::move(pool));
  }

  void SetFormat(AVPixelFormat format) { m_pixFormat = format; }
  void SetPlane(int index, uint8_t* pointer, int stride)
  {
    m_planes[index] = pointer;
    m_strides[index] = stride;
  }
  void GetPlanes(uint8_t* (&planes)[YuvImage::MAX_PLANES]) override
  {
    ++getPlanesCalls;
    for (int index = 0; index < YuvImage::MAX_PLANES; ++index)
      planes[index] = m_planes[index];
  }
  void GetStrides(int (&strides)[YuvImage::MAX_PLANES]) override
  {
    ++getStridesCalls;
    for (int index = 0; index < YuvImage::MAX_PLANES; ++index)
      strides[index] = m_strides[index];
  }
  void SyncStart() override { ++syncStarts; }
  void SyncEnd() override { ++syncEnds; }

  int syncStarts{};
  int syncEnds{};
  int getPlanesCalls{};
  int getStridesCalls{};

private:
  std::array<uint8_t*, YuvImage::MAX_PLANES> m_planes{};
  std::array<int, YuvImage::MAX_PLANES> m_strides{};
};

struct PictureFixture
{
  std::shared_ptr<CTestPool> pool{std::make_shared<CTestPool>()};
  CTestVideoBuffer buffer{pool};
  std::array<uint8_t, 64 * 48> y{};
  std::array<uint8_t, 64 * 48> u{};
  std::array<uint8_t, 64 * 48> v{};
  VideoPicture picture;
  bool released{};

  void Configure(AVPixelFormat format, uint32_t width = 16, uint32_t height = 8)
  {
    const auto* descriptor = av_pix_fmt_desc_get(format);
    ASSERT_NE(descriptor, nullptr);
    buffer.SetFormat(format);
    picture.videoBuffer = &buffer;
    picture.sourceColorState.layout.kind = KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES;
    picture.sourceColorState.layout.pixelFormat = format;
    picture.sourceColorState.layout.decodedWidth = width;
    picture.sourceColorState.layout.decodedHeight = height;
    picture.sourceColorState.layout.planeCount = av_pix_fmt_count_planes(format);
    picture.sourceColorState.layout.sampleDepth = descriptor->comp[0].depth;
    // FFmpeg's component shift describes bit alignment, not the byte width of
    // the allocated samples. yuv420p10le is 10-bit LSB-aligned data in a
    // 16-bit container, so derive storage from its per-component step.
    picture.sourceColorState.layout.storageDepth = descriptor->comp[0].step * 8;
    picture.sourceColorState.layout.packing = {
        picture.sourceColorState.layout.sampleDepth, picture.sourceColorState.layout.storageDepth,
        static_cast<uint8_t>(descriptor->comp[0].shift),
        descriptor->comp[0].shift == 0 ? KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED
                                       : KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED};

    const auto pixelStructure =
        KODI::VIDEO::DescribeVideoSourcePixelStructure(format);
    ASSERT_TRUE(pixelStructure.has_value());
    picture.sourceColorState.layout.pixelStructure = *pixelStructure;

    picture.pixelFormat = format;
    for (int plane = 0; plane < picture.sourceColorState.layout.planeCount; ++plane)
    {
      const auto& sourcePlane =
          picture.sourceColorState.layout.pixelStructure.planes[plane];

      const int planeWidth =
          AV_CEIL_RSHIFT(static_cast<int>(width), sourcePlane.widthShift);
      const int planeHeight =
          AV_CEIL_RSHIFT(static_cast<int>(height), sourcePlane.heightShift);
      auto* data = plane == 0 ? y.data() : plane == 1 ? u.data() : v.data();
      int bytesPerPixel = 1;
      for (int component = 0; component < descriptor->nb_components; ++component)
        if (descriptor->comp[component].plane == plane)
          bytesPerPixel = std::max(bytesPerPixel, descriptor->comp[component].step);
      buffer.SetPlane(plane, data, planeWidth * bytesPerPixel);
      ASSERT_GT(planeHeight, 0);
    }
  }

  ~PictureFixture() { ReleaseOwner(); }

  int ReleaseOwner()
  {
    if (!released)
    {
      picture.videoBuffer = nullptr;
      buffer.Release();
      released = true;
    }
    return pool->returns;
  }
};

VideoPictureIdentity PresentationIdentity()
{
  return {3, 5, 7};
}

RenderFrameHandle PrimaryHandle()
{
  return {2, 11};
}

LibplaceboFrameImportRequest Request(VideoPicture& picture, uint64_t contextGeneration = 7)
{
  const auto context = Context(contextGeneration);
  LibplaceboFrameImportRequest request{
      &picture, PresentationResourceLease::Primary(PrimaryHandle()), context,
      Backend(contextGeneration), {}};
  request.readiness = ProducerReadinessEvidence::ContextOrdered(request.resource, context);
  return request;
}

TEST(ProducerReadinessEvidenceTest, ContextOrderingBindsExactContextAndResource)
{
  const auto resource = PresentationResourceLease::Primary(PrimaryHandle());
  const auto context = Context();
  const auto evidence = ProducerReadinessEvidence::ContextOrdered(resource, context);

  EXPECT_EQ(ValidateProducerReadiness(&evidence, resource, context.physicalDevice, context),
            ProducerReadinessValidation::READY);
  EXPECT_EQ(ValidateProducerReadiness(&evidence, resource, context.physicalDevice,
                                      Context(context.contextGeneration + 1)),
            ProducerReadinessValidation::CONTEXT_MISMATCH);
  EXPECT_EQ(ValidateProducerReadiness(&evidence, PresentationResourceLease::Primary({3, 11}),
                                      context.physicalDevice, context),
            ProducerReadinessValidation::RESOURCE_MISMATCH);
}

TEST(ProducerReadinessEvidenceTest, ContextOrderingRejectsDifferentPhysicalDevice)
{
  const auto resource = PresentationResourceLease::Primary(PrimaryHandle());
  const auto evidence = ProducerReadinessEvidence::ContextOrdered(resource, Context());
  const auto differentDevice = GraphicsPhysicalDeviceIdentity{8};

  EXPECT_EQ(ValidateProducerReadiness(&evidence, resource, differentDevice, Context()),
            ProducerReadinessValidation::DEVICE_MISMATCH);
}

TEST(ProducerReadinessEvidenceTest, ExternalEvidenceBindsExactExportGeneration)
{
  const auto resource = PresentationResourceLease::Primary(PrimaryHandle());
  const auto context = Context();
  const ExternalImageExportIdentity exportIdentity{4, 55};
  const auto evidence =
      ProducerReadinessEvidence::ProducerSynchronized(resource, context.physicalDevice,
                                                       exportIdentity);

  EXPECT_EQ(ValidateProducerReadiness(&evidence, resource, context.physicalDevice, context,
                                      exportIdentity),
            ProducerReadinessValidation::READY);
  EXPECT_EQ(ValidateProducerReadiness(
                &evidence, resource, context.physicalDevice, context, {5, 55}),
            ProducerReadinessValidation::STALE_GENERATION);
}

TEST(ProducerReadinessEvidenceTest, MissingEvidenceFailsClosed)
{
  const auto resource = PresentationResourceLease::Primary(PrimaryHandle());
  const auto context = Context();

  EXPECT_EQ(ValidateProducerReadiness(nullptr, resource, context.physicalDevice, context),
            ProducerReadinessValidation::MISSING_EVIDENCE);
}

TEST(ProducerReadinessEvidenceTest, MissingPhysicalDeviceInvalidatesEvidence)
{
  const auto resource = PresentationResourceLease::Primary(PrimaryHandle());
  auto context = Context();
  auto evidence = ProducerReadinessEvidence::ContextOrdered(resource, context);
  evidence.producerDevice = {};

  EXPECT_FALSE(evidence.IsStructurallyValid());
  EXPECT_EQ(ValidateProducerReadiness(&evidence, resource, context.physicalDevice, context),
            ProducerReadinessValidation::INVALID_EVIDENCE);
}

TEST(ProducerReadinessEvidenceTest, MissingEvidenceCannotEnterSoftwareImporter)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  auto request = Request(fixture.picture);
  request.readiness.reset();

  CSoftwareFrameImporter importer{UploadApi()};
  EXPECT_EQ(importer.CanImport(request), LibplaceboFrameImportAdmission::STALE_CONTEXT);
}

std::shared_ptr<const SecondaryVideoContributorFrame> EnhancementContributor(
    AVPixelFormat format = AV_PIX_FMT_GRAY8, int width = 16, int height = 8)
{
  OwnedSecondaryVideoContributorFrame frame{av_frame_alloc()};
  EXPECT_NE(frame, nullptr);
  if (!frame)
    return {};
  frame->format = format;
  frame->width = width;
  frame->height = height;
  EXPECT_GE(av_frame_get_buffer(frame.get(), 32), 0);
  if (frame->data[0] == nullptr)
    return {};
  auto result = SecondaryVideoContributorFrame::Create({101, 7}, std::move(frame), {}, std::nullopt, 3);
  EXPECT_TRUE(result.IsCreated());
  return result.IsCreated()
             ? std::make_shared<SecondaryVideoContributorFrame>(std::move(*result.contributor))
             : std::shared_ptr<const SecondaryVideoContributorFrame>{};
}

LibplaceboSecondaryContributorImportRequest EnhancementRequest(
    std::shared_ptr<const SecondaryVideoContributorFrame> contributor)
{
  return {std::move(contributor),
          {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt,
           PresentationResourceLeaseIdentity{101, 3}},
          Context(), Backend()};
}

class SoftwareFrameImporterTest : public testing::Test
{
protected:
  void SetUp() override { g_upload = {}; }
};
} // namespace

TEST_F(SoftwareFrameImporterTest, ValidOnePlaneImportOwnsOneTextureWithoutSourceRetention)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  CSoftwareFrameImporter importer{UploadApi()};

  EXPECT_EQ(importer.CanImport(Request(fixture.picture)), LibplaceboFrameImportAdmission::ACCEPTED);
  EXPECT_EQ(fixture.buffer.getPlanesCalls, 0);
  EXPECT_EQ(fixture.buffer.getStridesCalls, 0);
  EXPECT_EQ(fixture.buffer.syncStarts, 0);
  EXPECT_EQ(fixture.buffer.syncEnds, 0);

  auto result = importer.Import(Request(fixture.picture));

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());
  EXPECT_EQ(result.imported->images.size(), 1U);
  EXPECT_EQ(result.imported->planes.size(), 1U);
  EXPECT_TRUE(result.imported->HasValidPlanes());
  EXPECT_TRUE(result.imported->layout.IsStructurallyValid());
  EXPECT_EQ(result.imported->resource, PresentationResourceLease::Primary(PrimaryHandle()));
  EXPECT_EQ(fixture.buffer.syncStarts, 1);
  EXPECT_EQ(fixture.buffer.syncEnds, 1);
  EXPECT_EQ(fixture.pool->returns, 0);
  EXPECT_EQ(fixture.ReleaseOwner(), 1);
  EXPECT_TRUE(std::is_move_constructible_v<LibplaceboImportedResourceBundle>);
  EXPECT_FALSE(std::is_copy_constructible_v<LibplaceboImportedResourceBundle>);
}

TEST_F(SoftwareFrameImporterTest, EnhancementImportOwnsExactContributorUntilRetirement)
{
  CSoftwareFrameImporter importer{UploadApi()};
  auto contributor = EnhancementContributor();
  ASSERT_TRUE(contributor);
  std::weak_ptr<const SecondaryVideoContributorFrame> weakContributor = contributor;
  auto request = EnhancementRequest(contributor);

  ASSERT_EQ(importer.CanImportSecondary(request), LibplaceboFrameImportAdmission::ACCEPTED);
  auto result = importer.ImportSecondary(request);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  EXPECT_EQ(result.imported->resource.presentation.role,
            PresentationResourceRole::ENHANCEMENT_LAYER);
  EXPECT_TRUE(result.imported->HasImportedSourceLifetime());
  EXPECT_TRUE(result.imported->HasValidPlanes());

  contributor.reset();
  request.contributor.reset();
  EXPECT_FALSE(weakContributor.expired());
  ASSERT_EQ(importer.Retire(*result.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  result.imported.reset();
  EXPECT_TRUE(weakContributor.expired());
}

TEST_F(SoftwareFrameImporterTest, EnhancementYuv420p10leUsesThree16BitLsbAlignedPlanes)
{
  CSoftwareFrameImporter importer{UploadApi()};
  auto contributor = EnhancementContributor(AV_PIX_FMT_YUV420P10LE);
  ASSERT_TRUE(contributor);

  auto result = importer.ImportSecondary(EnhancementRequest(contributor));

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  EXPECT_EQ(result.imported->resource.presentation.role,
            PresentationResourceRole::ENHANCEMENT_LAYER);
  EXPECT_EQ(result.imported->layout.sampleDepth, 10);
  EXPECT_EQ(result.imported->layout.storageDepth, 16);
  EXPECT_EQ(result.imported->layout.bitShift, 0);
  ASSERT_EQ(result.imported->planes.size(), 3U);
  ASSERT_EQ(g_upload.uploads.size(), 3U);
  EXPECT_EQ(g_upload.uploads[0].width, 16);
  EXPECT_EQ(g_upload.uploads[0].height, 8);
  EXPECT_EQ(g_upload.uploads[1].width, 8);
  EXPECT_EQ(g_upload.uploads[1].height, 4);
  EXPECT_EQ(g_upload.uploads[2].width, 8);
  EXPECT_EQ(g_upload.uploads[2].height, 4);
  for (const auto& upload : g_upload.uploads)
  {
    EXPECT_EQ(upload.pixel_stride, 2U);
    EXPECT_EQ(upload.component_size[0], 16);
  }
}

TEST_F(SoftwareFrameImporterTest, PrimaryYuv420p10leUsesThree16BitLsbAlignedPlanes)
{
  // The P7 software-primary probe uses the ordinary primary software importer,
  // not the VAAPI/DMA-BUF path. Keep the 10-bit-in-16-bit-container contract
  // explicit here: it must not regress to a 10-bit storage assumption.
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_YUV420P10LE);
  CSoftwareFrameImporter importer{UploadApi()};

  const auto result = importer.Import(Request(fixture.picture));

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  EXPECT_EQ(result.imported->resource.presentation.role, PresentationResourceRole::PRIMARY);
  EXPECT_EQ(result.imported->layout.sampleDepth, 10);
  EXPECT_EQ(result.imported->layout.storageDepth, 16);
  EXPECT_EQ(result.imported->layout.bitShift, 0);
  ASSERT_EQ(result.imported->planes.size(), 3U);
  ASSERT_EQ(g_upload.uploads.size(), 3U);
  EXPECT_EQ(g_upload.uploads[0].width, 16);
  EXPECT_EQ(g_upload.uploads[0].height, 8);
  for (std::size_t plane = 1; plane < g_upload.uploads.size(); ++plane)
  {
    EXPECT_EQ(g_upload.uploads[plane].width, 8);
    EXPECT_EQ(g_upload.uploads[plane].height, 4);
  }
  for (const auto& upload : g_upload.uploads)
  {
    EXPECT_EQ(upload.pixel_stride, 2U);
    EXPECT_EQ(upload.component_size[0], 16);
  }
}

TEST_F(SoftwareFrameImporterTest, TemporarySourceReferenceAndCpuAccessAreBalancedOnFailure)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_NV12);
  g_upload.failUploadAt = 2;
  g_upload.leaveTextureOnFailure = true;
  CSoftwareFrameImporter importer{UploadApi()};

  const auto result = importer.Import(Request(fixture.picture));

  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(fixture.buffer.syncStarts, 1);
  EXPECT_EQ(fixture.buffer.syncEnds, 1);
  EXPECT_EQ(fixture.ReleaseOwner(), 1);
}

TEST_F(SoftwareFrameImporterTest, ReusesOnlyAfterImporterRetirement)
{
  CSoftwareFrameImporter importer{1, UploadApi()};

  PictureFixture firstFixture;
  firstFixture.Configure(AV_PIX_FMT_GRAY8);
  auto first = importer.Import(Request(firstFixture.picture));
  ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(first.imported);
  const auto firstTexture = first.imported->planes.front().texture;
  EXPECT_EQ(importer.ReusableTextureCount(), 0U);

  ASSERT_EQ(importer.Retire(*first.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(importer.ReusableTextureCount(), 1U);

  PictureFixture secondFixture;
  secondFixture.Configure(AV_PIX_FMT_GRAY8);
  auto second = importer.Import(Request(secondFixture.picture));
  ASSERT_EQ(second.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(second.imported);
  ASSERT_GE(g_upload.inputTextures.size(), 2U);
  EXPECT_EQ(g_upload.inputTextures[1], firstTexture);
  EXPECT_EQ(second.imported->planes.front().texture, firstTexture);
  EXPECT_EQ(importer.ReusableTextureCount(), 0U);

  ASSERT_EQ(importer.Retire(*second.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(importer.ReusableTextureCount(), 0U);
  EXPECT_EQ(g_upload.destroyCalls, 1);
}

TEST_F(SoftwareFrameImporterTest, DrainOfEmptyPoolNeedsNoBackend)
{
  CSoftwareFrameImporter importer{1, UploadApi()};
  EXPECT_EQ(importer.DrainReusableTextures(LibplaceboBackendSnapshot{}),
            LibplaceboOperationStatus::SUCCESS);

  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  auto imported = importer.Import(Request(fixture.picture));
  ASSERT_EQ(imported.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(imported.imported);
  ASSERT_EQ(importer.Retire(*imported.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(importer.ReusableTextureCount(), 1U);

  // A pooled texture is only destroyed against a ready backend.
  EXPECT_EQ(importer.DrainReusableTextures(LibplaceboBackendSnapshot{}),
            LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_EQ(importer.ReusableTextureCount(), 1U);
  EXPECT_EQ(g_upload.destroyCalls, 0);
  ASSERT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(importer.ReusableTextureCount(), 0U);
  EXPECT_EQ(g_upload.destroyCalls, 1);
}

TEST_F(SoftwareFrameImporterTest, ExactYuvPlaneAllocationClassesAreReused)
{
  CSoftwareFrameImporter importer{2, UploadApi()};

  PictureFixture firstFixture;
  firstFixture.Configure(AV_PIX_FMT_NV12, 3840, 2160);
  auto first = importer.Import(Request(firstFixture.picture));
  ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(first.imported);
  ASSERT_EQ(first.imported->planes.size(), 2U);
  const auto firstY = first.imported->planes[0].texture;
  const auto firstUv = first.imported->planes[1].texture;
  ASSERT_NE(firstY, firstUv);
  ASSERT_EQ(g_upload.uploads[0].width, 3840);
  ASSERT_EQ(g_upload.uploads[0].height, 2160);
  ASSERT_EQ(g_upload.uploads[1].width, 1920);
  ASSERT_EQ(g_upload.uploads[1].height, 1080);

  ASSERT_EQ(importer.Retire(*first.imported, Backend()), LibplaceboOperationStatus::SUCCESS);

  PictureFixture secondFixture;
  secondFixture.Configure(AV_PIX_FMT_NV12, 3840, 2160);
  auto second = importer.Import(Request(secondFixture.picture));
  ASSERT_EQ(second.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(second.imported);
  ASSERT_EQ(g_upload.inputTextures.size(), 4U);
  EXPECT_EQ(g_upload.inputTextures[2], firstY);
  EXPECT_EQ(g_upload.inputTextures[3], firstUv);
  EXPECT_EQ(second.imported->planes[0].texture, firstY);
  EXPECT_EQ(second.imported->planes[1].texture, firstUv);
  EXPECT_EQ(g_upload.freshAllocations, 2);
  EXPECT_EQ(g_upload.backingRecreations, 0);
  EXPECT_EQ(importer.GetReusableTextureDiagnostics().poolHits, 2U);

  ASSERT_EQ(importer.Retire(*second.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
}

TEST_F(SoftwareFrameImporterTest, ReusableTextureStorageRemainsBoundedOverLongRun)
{
  constexpr std::size_t capacity = 2;
  CSoftwareFrameImporter importer{capacity, UploadApi()};

  for (int iteration = 0; iteration < 10000; ++iteration)
  {
    PictureFixture fixture;
    fixture.Configure(AV_PIX_FMT_NV12);
    auto result = importer.Import(Request(fixture.picture));
    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(result.imported);
    ASSERT_EQ(importer.ReusableTextureCount(), 0U);
    ASSERT_EQ(importer.Retire(*result.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
    EXPECT_LE(importer.ReusableTextureCount(), capacity);
  }

  EXPECT_EQ(importer.ReusableTextureCount(), capacity);
  EXPECT_EQ(g_upload.freshAllocations, 2);
  EXPECT_EQ(g_upload.backingRecreations, 0);
  EXPECT_EQ(g_upload.exactReuse, 19998);
  EXPECT_EQ(importer.GetReusableTextureDiagnostics().maximumFree, capacity);
  EXPECT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_upload.destroyCalls, static_cast<int>(capacity));
}

TEST_F(SoftwareFrameImporterTest, GeometryTransitionNeverCrossesAllocationClasses)
{
  CSoftwareFrameImporter importer{4, UploadApi()};

  PictureFixture fourK;
  fourK.Configure(AV_PIX_FMT_NV12, 3840, 2160);
  auto first = importer.Import(Request(fourK.picture));
  ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(first.imported);
  const auto fourKY = first.imported->planes[0].texture;
  const auto fourKUv = first.imported->planes[1].texture;
  ASSERT_EQ(importer.Retire(*first.imported, Backend()), LibplaceboOperationStatus::SUCCESS);

  PictureFixture oneK;
  oneK.Configure(AV_PIX_FMT_NV12, 1920, 1080);
  auto second = importer.Import(Request(oneK.picture));
  ASSERT_EQ(second.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(second.imported);
  EXPECT_EQ(g_upload.inputTextures[2], nullptr);
  EXPECT_EQ(g_upload.inputTextures[3], nullptr);
  EXPECT_NE(second.imported->planes[0].texture, fourKY);
  EXPECT_NE(second.imported->planes[1].texture, fourKUv);
  ASSERT_EQ(importer.Retire(*second.imported, Backend()), LibplaceboOperationStatus::SUCCESS);

  PictureFixture thirdFixture;
  thirdFixture.Configure(AV_PIX_FMT_NV12, 3840, 2160);
  auto third = importer.Import(Request(thirdFixture.picture));
  ASSERT_EQ(third.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(third.imported);
  EXPECT_EQ(third.imported->planes[0].texture, fourKY);
  EXPECT_EQ(third.imported->planes[1].texture, fourKUv);
  EXPECT_EQ(g_upload.backingRecreations, 0);
  EXPECT_LE(importer.ReusableTextureCount(), 4U);

  ASSERT_EQ(importer.Retire(*third.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
}

TEST_F(SoftwareFrameImporterTest, FormatTransitionDoesNotReuseEqualDimensions)
{
  CSoftwareFrameImporter importer{2, UploadApi()};

  PictureFixture narrow;
  narrow.Configure(AV_PIX_FMT_GRAY8, 16, 8);
  auto first = importer.Import(Request(narrow.picture));
  ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(first.imported);
  const auto narrowTexture = first.imported->planes.front().texture;
  ASSERT_EQ(importer.Retire(*first.imported, Backend()), LibplaceboOperationStatus::SUCCESS);

  PictureFixture wide;
  wide.Configure(AV_PIX_FMT_GRAY16LE, 16, 8);
  auto second = importer.Import(Request(wide.picture));
  ASSERT_EQ(second.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(second.imported);
  EXPECT_EQ(g_upload.inputTextures[1], nullptr);
  EXPECT_NE(second.imported->planes.front().texture, narrowTexture);
  ASSERT_EQ(importer.Retire(*second.imported, Backend()), LibplaceboOperationStatus::SUCCESS);

  PictureFixture narrowAgain;
  narrowAgain.Configure(AV_PIX_FMT_GRAY8, 16, 8);
  auto third = importer.Import(Request(narrowAgain.picture));
  ASSERT_EQ(third.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(third.imported);
  EXPECT_EQ(g_upload.inputTextures[2], narrowTexture);
  EXPECT_EQ(g_upload.backingRecreations, 0);

  ASSERT_EQ(importer.Retire(*third.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
}

TEST_F(SoftwareFrameImporterTest, UploadFailureDiscardsAcquiredTextureAndRollsBackPool)
{
  CSoftwareFrameImporter importer{1, UploadApi()};

  PictureFixture seedFixture;
  seedFixture.Configure(AV_PIX_FMT_GRAY8);
  auto seed = importer.Import(Request(seedFixture.picture));
  ASSERT_EQ(seed.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(seed.imported);
  const auto seedTexture = seed.imported->planes.front().texture;
  ASSERT_EQ(importer.Retire(*seed.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(importer.ReusableTextureCount(), 1U);

  g_upload.failUploadAt = g_upload.uploadCalls + 1;
  g_upload.leaveTextureOnFailure = true;
  PictureFixture failedFixture;
  failedFixture.Configure(AV_PIX_FMT_GRAY8);
  const auto failed = importer.Import(Request(failedFixture.picture));
  EXPECT_EQ(failed.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_FALSE(failed.imported);
  EXPECT_EQ(importer.ReusableTextureCount(), 0U);
  EXPECT_EQ(g_upload.destroyCalls, 1);

  g_upload.failUploadAt = 0;
  g_upload.leaveTextureOnFailure = false;
  PictureFixture recoveryFixture;
  recoveryFixture.Configure(AV_PIX_FMT_GRAY8);
  auto recovery = importer.Import(Request(recoveryFixture.picture));
  ASSERT_EQ(recovery.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(recovery.imported);
  ASSERT_GE(g_upload.inputTextures.size(), 3U);
  EXPECT_EQ(g_upload.inputTextures[2], nullptr);
  EXPECT_NE(recovery.imported->planes.front().texture, seedTexture);
  ASSERT_EQ(importer.Retire(*recovery.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
}

TEST_F(SoftwareFrameImporterTest, LiveImportedTextureCannotBeReusedConcurrently)
{
  CSoftwareFrameImporter importer{1, UploadApi()};
  PictureFixture firstFixture;
  firstFixture.Configure(AV_PIX_FMT_GRAY8);
  auto first = importer.Import(Request(firstFixture.picture));
  ASSERT_EQ(first.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(first.imported);
  const auto firstTexture = first.imported->planes.front().texture;

  PictureFixture secondFixture;
  secondFixture.Configure(AV_PIX_FMT_GRAY8);
  auto second = importer.Import(Request(secondFixture.picture));
  ASSERT_EQ(second.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(second.imported);
  ASSERT_GE(g_upload.inputTextures.size(), 2U);
  EXPECT_EQ(g_upload.inputTextures[1], nullptr);
  EXPECT_NE(second.imported->planes.front().texture, firstTexture);

  ASSERT_EQ(importer.Retire(*first.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  ASSERT_EQ(importer.Retire(*second.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(importer.ReusableTextureCount(), 1U);
  ASSERT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
}

TEST_F(SoftwareFrameImporterTest, SlotCompletionAndBorrowGatesPrecedeTextureReuse)
{
  CSoftwareFrameImporter importer{1, UploadApi()};
  CLibplaceboRendererSlots slots{1};
  const auto resources = PresentationResourceSet::SinglePrimary(PresentationIdentity(),
                                                                 PrimaryHandle());
  const auto reservation = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(reservation.IsAccepted());

  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  auto imported = importer.Import(Request(fixture.picture));
  ASSERT_EQ(imported.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(imported.imported);
  ASSERT_EQ(slots.AttachImportedResource(reservation.handle, resources.primary, Context(),
                                         *imported.imported, importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);

  auto borrow = slots.AcquireImportedResourceBorrow(reservation.handle,
                                                    resources.presentationIdentity,
                                                    resources.primary, Context());
  ASSERT_TRUE(borrow.IsAccepted());
  const RendererWorkIdentity work{reservation.handle, resources.primary, 1, {}};
  ASSERT_EQ(slots.RegisterWorkForStructuralOwnership(work, Context()),
            RendererWorkTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(reservation.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);

  EXPECT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(importer.ReusableTextureCount(), 0U);

  auto snapshot = slots.Snapshot(reservation.handle);
  ASSERT_TRUE(snapshot);
  auto completion = snapshot->resourceStates.front().outstandingWork.front();
  completion.state = RendererCompletionState::COMPLETE;
  ASSERT_EQ(slots.ReconcileWorkCompletion(completion), RendererWorkTransitionStatus::ACCEPTED);
  borrow.borrow->Reset();

  ASSERT_EQ(slots.RetireImportedResource(reservation.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(importer.ReusableTextureCount(), 1U);
  ASSERT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
}

TEST_F(SoftwareFrameImporterTest, PoolDrainRequiresTheCreatingBackendContext)
{
  CSoftwareFrameImporter importer{1, UploadApi()};
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  auto result = importer.Import(Request(fixture.picture));
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  ASSERT_EQ(importer.Retire(*result.imported, Backend()), LibplaceboOperationStatus::SUCCESS);

  EXPECT_EQ(importer.DrainReusableTextures(Backend(8)), LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_EQ(importer.ReusableTextureCount(), 1U);
  EXPECT_EQ(importer.DrainReusableTextures(Backend()), LibplaceboOperationStatus::SUCCESS);
}

TEST_F(SoftwareFrameImporterTest, Yuv420pNv12AndP010MapOneLeaseToCorrectPlaneCounts)
{
  for (const auto format : {AV_PIX_FMT_YUV420P, AV_PIX_FMT_NV12, AV_PIX_FMT_P010LE})
  {
    g_upload = {};
    PictureFixture fixture;
    fixture.Configure(format);
    CSoftwareFrameImporter importer{UploadApi()};
    auto result = importer.Import(Request(fixture.picture));
    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
    ASSERT_TRUE(result.imported.has_value());
    const auto expected = static_cast<size_t>(av_pix_fmt_count_planes(format));
    EXPECT_EQ(result.imported->planes.size(), expected);
    EXPECT_EQ(result.imported->images.size(), expected);
    EXPECT_TRUE(result.imported->layout.IsStructurallyValid());
    EXPECT_EQ(result.imported->layout.planes.size(), expected);
    EXPECT_EQ(g_upload.uploads.front().width, 16);
    EXPECT_EQ(g_upload.uploads.front().height, 8);
    if (format == AV_PIX_FMT_YUV420P)
    {
      EXPECT_EQ(g_upload.uploads[1].width, 8);
      EXPECT_EQ(g_upload.uploads[1].height, 4);
      EXPECT_EQ(g_upload.uploads[1].pixel_stride, 1);
    }
    if (format == AV_PIX_FMT_NV12 || format == AV_PIX_FMT_P010LE)
    {
      EXPECT_EQ(g_upload.uploads[1].width, 8);
      EXPECT_EQ(g_upload.uploads[1].height, 4);
      EXPECT_EQ(g_upload.uploads[1].pixel_stride, format == AV_PIX_FMT_NV12 ? 2 : 4);
    }
    for (const auto& plane : result.imported->planes)
    {
      EXPECT_EQ(result.imported->resource, PresentationResourceLease::Primary(PrimaryHandle()));
      EXPECT_NE(plane.texture, nullptr);
    }
  }
}


// FS2-A qualified software topology matrix

TEST_F(SoftwareFrameImporterTest, Planar420422444ImportMatchesQualifiedSourceTopology)
{
  const std::array<AVPixelFormat, 9> formats{
      AV_PIX_FMT_YUV420P,
      AV_PIX_FMT_YUV420P10LE,
      AV_PIX_FMT_YUV420P12LE,
      AV_PIX_FMT_YUV422P,
      AV_PIX_FMT_YUV422P10LE,
      AV_PIX_FMT_YUV422P12LE,
      AV_PIX_FMT_YUV444P,
      AV_PIX_FMT_YUV444P10LE,
      AV_PIX_FMT_YUV444P12LE,
  };

  for (const AVPixelFormat format : formats)
  {
    g_upload = {};

    PictureFixture fixture;
    fixture.Configure(format);

    const auto& layout = fixture.picture.sourceColorState.layout;
    ASSERT_TRUE(layout.pixelStructure.IsSpecified());
    ASSERT_TRUE(layout.pixelStructure.IsStructurallyValid());

    CSoftwareFrameImporter importer{UploadApi()};
    auto result = importer.Import(Request(fixture.picture));

    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS)
        << "format=" << static_cast<int>(format);
    ASSERT_TRUE(result.imported.has_value())
        << "format=" << static_cast<int>(format);

    const auto planeCount =
        static_cast<std::size_t>(layout.pixelStructure.planeCount);

    ASSERT_EQ(result.imported->layout.planes.size(), planeCount);
    ASSERT_EQ(result.imported->planes.size(), planeCount);
    ASSERT_EQ(result.imported->images.size(), planeCount);
    ASSERT_EQ(g_upload.uploads.size(), planeCount);

    EXPECT_EQ(result.imported->layout.sampleDepth,
              layout.packing.sampleDepth);
    EXPECT_EQ(result.imported->layout.storageDepth,
              layout.packing.storageDepth);
    EXPECT_EQ(result.imported->layout.bitShift,
              layout.packing.bitShift);

    for (std::size_t plane = 0; plane < planeCount; ++plane)
    {
      const auto& sourcePlane = layout.pixelStructure.planes[plane];
      const auto& importedPlane = result.imported->layout.planes[plane];
      const auto& upload = g_upload.uploads[plane];

      const uint32_t expectedWidth =
          static_cast<uint32_t>(
              AV_CEIL_RSHIFT(static_cast<int>(layout.decodedWidth),
                             sourcePlane.widthShift));
      const uint32_t expectedHeight =
          static_cast<uint32_t>(
              AV_CEIL_RSHIFT(static_cast<int>(layout.decodedHeight),
                             sourcePlane.heightShift));

      EXPECT_EQ(importedPlane.width, expectedWidth)
          << "format=" << static_cast<int>(format)
          << " plane=" << plane;
      EXPECT_EQ(importedPlane.height, expectedHeight)
          << "format=" << static_cast<int>(format)
          << " plane=" << plane;
      EXPECT_EQ(importedPlane.componentCount, sourcePlane.componentCount)
          << "format=" << static_cast<int>(format)
          << " plane=" << plane;

      EXPECT_EQ(upload.width, expectedWidth)
          << "format=" << static_cast<int>(format)
          << " plane=" << plane;
      EXPECT_EQ(upload.height, expectedHeight)
          << "format=" << static_cast<int>(format)
          << " plane=" << plane;
    }
  }
}

TEST_F(SoftwareFrameImporterTest, MalformedQualifiedSourceTopologyFailsBeforeUpload)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_YUV422P10LE);

  ASSERT_TRUE(
      fixture.picture.sourceColorState.layout.pixelStructure.IsStructurallyValid());

  // Make the declared plane topology contradict the component ownership.
  ++fixture.picture.sourceColorState.layout.pixelStructure.planes[1].componentCount;

  EXPECT_FALSE(
      fixture.picture.sourceColorState.layout.pixelStructure.IsStructurallyValid());

  CSoftwareFrameImporter importer{UploadApi()};

  EXPECT_EQ(importer.CanImport(Request(fixture.picture)),
            LibplaceboFrameImportAdmission::INVALID_REQUEST);

  const auto result = importer.Import(Request(fixture.picture));

  EXPECT_EQ(result.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_FALSE(result.imported.has_value());
  EXPECT_EQ(g_upload.uploadCalls, 0);
}


// FS2-B descriptor-qualified P0xx software formats

TEST(TestSoftwareFrameImporterCapability, DescribesP0xxPackingExactly)
{
  struct Case
  {
    AVPixelFormat format;
    uint8_t sampleDepth;
    uint8_t storageDepth;
    uint8_t bitShift;
  };

  const std::array cases{
      Case{AV_PIX_FMT_P010LE, 10, 16, 6},
      Case{AV_PIX_FMT_P012LE, 12, 16, 4},
      Case{AV_PIX_FMT_P016LE, 16, 16, 0},
  };

  for (const auto& test : cases)
  {
    const auto capability =
        DescribeSoftwareFormatCapability(test.format);

    ASSERT_TRUE(capability.has_value())
        << "format=" << static_cast<int>(test.format);

    EXPECT_EQ(capability->planeCount, 2);
    EXPECT_EQ(capability->sampleDepth, test.sampleDepth);
    EXPECT_EQ(capability->storageDepth, test.storageDepth);
    EXPECT_EQ(capability->bitShift, test.bitShift);
  }
}

TEST(TestSoftwareFrameImporterCapability,
     AdvertisesQualifiedP0xxAndFiltersRejectedPacked422)
{
  const auto formats = GetMapperQualifiedSoftwareFormats();

  const auto contains =
      [&formats](AVPixelFormat format)
  {
    return std::find(formats.begin(), formats.end(), format) != formats.end();
  };

  EXPECT_TRUE(contains(AV_PIX_FMT_P010));
  EXPECT_TRUE(contains(AV_PIX_FMT_P012));
  EXPECT_TRUE(contains(AV_PIX_FMT_P016));

  // These remain in the candidate corpus deliberately, but libplacebo
  // 7.360.1's FFmpeg mapper rejects their unequal component strides.
  EXPECT_FALSE(contains(AV_PIX_FMT_YUYV422));
  EXPECT_FALSE(contains(AV_PIX_FMT_UYVY422));
}

TEST(TestLibplaceboPrimaryFrameRoute, ResolvesOnlyByNeutralSourceLayout)
{
  EXPECT_EQ(ResolveLibplaceboPrimaryFrameRoute(KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES),
            std::optional{LibplaceboFrameImporterKind::SOFTWARE});
  EXPECT_EQ(ResolveLibplaceboPrimaryFrameRoute(KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES),
            std::optional{LibplaceboFrameImporterKind::VAAPI});
  EXPECT_FALSE(
      ResolveLibplaceboPrimaryFrameRoute(KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE)
          .has_value());
  EXPECT_FALSE(
      ResolveLibplaceboPrimaryFrameRoute(KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN).has_value());
}

namespace
{
struct TrackingPrimaryImporter
{
  LibplaceboFrameImporterKind kind;
  LibplaceboFrameImportAdmission admission;
  int calls{};

  LibplaceboFrameImportAdmission CanImport()
  {
    ++calls;
    return admission;
  }
};

LibplaceboFrameImportAdmission AdmitSelectedPrimaryRoute(
    KODI::VIDEO::VideoSourceLayoutKind layoutKind,
    TrackingPrimaryImporter& software,
    TrackingPrimaryImporter& vaapi)
{
  const auto selected = ResolveLibplaceboPrimaryFrameRoute(layoutKind);
  if (!selected)
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;

  return *selected == LibplaceboFrameImporterKind::SOFTWARE ? software.CanImport()
         : *selected == LibplaceboFrameImporterKind::VAAPI ? vaapi.CanImport()
                                                            : LibplaceboFrameImportAdmission::
                                                                  UNSUPPORTED_SOURCE;
}
} // namespace

TEST(TestLibplaceboPrimaryFrameRoute, SelectedRouteAdmitsExactlyOnePrimaryImporter)
{
  for (const auto [layoutKind, selectedKind] :
       {std::pair{KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES,
                  LibplaceboFrameImporterKind::SOFTWARE},
        std::pair{KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES,
                  LibplaceboFrameImporterKind::VAAPI}})
  {
    TrackingPrimaryImporter software{LibplaceboFrameImporterKind::SOFTWARE,
                                     LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE};
    TrackingPrimaryImporter vaapi{LibplaceboFrameImporterKind::VAAPI,
                                  LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE};
    const auto admission = AdmitSelectedPrimaryRoute(layoutKind, software, vaapi);

    EXPECT_EQ(admission, LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE);
    EXPECT_EQ(selectedKind == LibplaceboFrameImporterKind::SOFTWARE ? software.calls : vaapi.calls,
              1);
    EXPECT_EQ(selectedKind == LibplaceboFrameImporterKind::SOFTWARE ? vaapi.calls : software.calls,
              0);
  }
}

TEST(TestLibplaceboPrimaryFrameRoute, OpaqueAndUnknownNeverProbePrimaryImporters)
{
  for (const auto layoutKind : {KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE,
                                KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN})
  {
    TrackingPrimaryImporter software{LibplaceboFrameImporterKind::SOFTWARE,
                                     LibplaceboFrameImportAdmission::ACCEPTED};
    TrackingPrimaryImporter vaapi{LibplaceboFrameImporterKind::VAAPI,
                                  LibplaceboFrameImportAdmission::ACCEPTED};

    EXPECT_EQ(AdmitSelectedPrimaryRoute(layoutKind, software, vaapi),
              LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE);
    EXPECT_EQ(software.calls, 0);
    EXPECT_EQ(vaapi.calls, 0);
  }
}

TEST_F(SoftwareFrameImporterTest, RejectsMapperLayoutMismatchBeforeUpload)
{
  struct Mismatch
  {
    const char* name;
    void (*mutate)(KODI::VIDEO::VideoSourceLayout&);
  };

  const std::array mismatches{
      Mismatch{"pixelFormat", [](auto& layout) { layout.pixelFormat = AV_PIX_FMT_YUV420P; }},
      Mismatch{"planeCount", [](auto& layout) { ++layout.planeCount; }},
      Mismatch{"sampleDepth", [](auto& layout) { ++layout.sampleDepth; }},
      Mismatch{"storageDepth", [](auto& layout) { ++layout.storageDepth; }},
      Mismatch{"bitShift", [](auto& layout) { ++layout.packing.bitShift; }},
  };

  for (const auto& mismatch : mismatches)
  {
    PictureFixture fixture;
    fixture.Configure(AV_PIX_FMT_P010LE);
    mismatch.mutate(fixture.picture.sourceColorState.layout);
    CSoftwareFrameImporter importer{UploadApi()};

    EXPECT_EQ(importer.CanImport(Request(fixture.picture)),
              LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE)
        << mismatch.name;
    EXPECT_EQ(g_upload.uploadCalls, 0) << mismatch.name;
    g_upload = {};
  }
}

TEST_F(SoftwareFrameImporterTest, PackedYuyvAndUyvyRemainUnsupportedSources)
{
  for (const auto format : {AV_PIX_FMT_YUYV422, AV_PIX_FMT_UYVY422})
  {
    PictureFixture fixture;
    fixture.Configure(format);
    CSoftwareFrameImporter importer{UploadApi()};

    EXPECT_EQ(importer.CanImport(Request(fixture.picture)),
              LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE)
        << static_cast<int>(format);
  }
}

TEST_F(SoftwareFrameImporterTest,
       P0xxImportMatchesQualifiedSourceTopologyAndPacking)
{
  struct Case
  {
    AVPixelFormat format;
    uint8_t sampleDepth;
    uint8_t storageDepth;
    uint8_t bitShift;
  };

  const std::array cases{
      Case{AV_PIX_FMT_P010LE, 10, 16, 6},
      Case{AV_PIX_FMT_P012LE, 12, 16, 4},
      Case{AV_PIX_FMT_P016LE, 16, 16, 0},
  };

  for (const auto& test : cases)
  {
    g_upload = {};

    PictureFixture fixture;
    fixture.Configure(test.format);

    const auto& source = fixture.picture.sourceColorState.layout;

    ASSERT_TRUE(source.pixelStructure.IsSpecified());
    ASSERT_TRUE(source.pixelStructure.IsStructurallyValid());

    EXPECT_EQ(source.planeCount, 2);
    EXPECT_EQ(source.sampleDepth, test.sampleDepth);
    EXPECT_EQ(source.storageDepth, test.storageDepth);
    EXPECT_EQ(source.packing.bitShift, test.bitShift);

    EXPECT_EQ(source.pixelStructure.planes[0].componentCount, 1);
    EXPECT_EQ(source.pixelStructure.planes[1].componentCount, 2);
    EXPECT_EQ(source.pixelStructure.planes[0].widthShift, 0);
    EXPECT_EQ(source.pixelStructure.planes[0].heightShift, 0);
    EXPECT_EQ(source.pixelStructure.planes[1].widthShift, 1);
    EXPECT_EQ(source.pixelStructure.planes[1].heightShift, 1);

    CSoftwareFrameImporter importer{UploadApi()};
    const auto result = importer.Import(Request(fixture.picture));

    ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS)
        << "format=" << static_cast<int>(test.format);
    ASSERT_TRUE(result.imported.has_value())
        << "format=" << static_cast<int>(test.format);

    EXPECT_EQ(result.imported->layout.sampleDepth, test.sampleDepth);
    EXPECT_EQ(result.imported->layout.storageDepth, test.storageDepth);
    EXPECT_EQ(result.imported->layout.bitShift, test.bitShift);

    ASSERT_EQ(result.imported->layout.planes.size(), 2U);
    ASSERT_EQ(g_upload.uploads.size(), 2U);

    EXPECT_EQ(result.imported->layout.planes[0].componentCount, 1);
    EXPECT_EQ(result.imported->layout.planes[1].componentCount, 2);

    EXPECT_EQ(result.imported->layout.planes[0].width,
              source.decodedWidth);
    EXPECT_EQ(result.imported->layout.planes[0].height,
              source.decodedHeight);

    EXPECT_EQ(result.imported->layout.planes[1].width,
              static_cast<uint32_t>(
                  AV_CEIL_RSHIFT(static_cast<int>(source.decodedWidth), 1)));
    EXPECT_EQ(result.imported->layout.planes[1].height,
              static_cast<uint32_t>(
                  AV_CEIL_RSHIFT(static_cast<int>(source.decodedHeight), 1)));
  }
}


// FS2-C qualified GBRP RGB semantics

TEST(TestSoftwareFrameImporterCapability,
     DescribesAndAdvertisesQualifiedGbrpFormats)
{
  struct Case
  {
    AVPixelFormat format;
    uint8_t sampleDepth;
    uint8_t storageDepth;
    uint8_t bitShift;
  };

  const std::array cases{
      Case{AV_PIX_FMT_GBRP, 8, 8, 0},
      Case{AV_PIX_FMT_GBRP10, 10, 16, 0},
      Case{AV_PIX_FMT_GBRP12, 12, 16, 0},
  };

  const auto formats = GetMapperQualifiedSoftwareFormats();

  const auto contains =
      [&formats](AVPixelFormat format)
  {
    return std::find(formats.begin(), formats.end(), format) !=
           formats.end();
  };

  for (const auto& test : cases)
  {
    const auto capability =
        DescribeSoftwareFormatCapability(test.format);

    ASSERT_TRUE(capability.has_value())
        << "format=" << static_cast<int>(test.format);

    EXPECT_EQ(capability->planeCount, 3);
    EXPECT_EQ(capability->sampleDepth, test.sampleDepth);
    EXPECT_EQ(capability->storageDepth, test.storageDepth);
    EXPECT_EQ(capability->bitShift, test.bitShift);

    EXPECT_TRUE(contains(test.format))
        << "format=" << static_cast<int>(test.format);
  }
}

TEST_F(SoftwareFrameImporterTest,
       GbrpImportPreservesPhysicalPlaneToLogicalRgbMapping)
{
  struct Case
  {
    AVPixelFormat format;
    uint8_t sampleDepth;
    uint8_t storageDepth;
  };

  const std::array cases{
      Case{AV_PIX_FMT_GBRP, 8, 8},
      Case{AV_PIX_FMT_GBRP10, 10, 16},
      Case{AV_PIX_FMT_GBRP12, 12, 16},
  };

  for (const auto& test : cases)
  {
    g_upload = {};

    PictureFixture fixture;
    fixture.Configure(test.format);

    const auto& source =
        fixture.picture.sourceColorState.layout;

    ASSERT_TRUE(source.pixelStructure.IsSpecified());
    ASSERT_TRUE(source.pixelStructure.IsStructurallyValid());

    EXPECT_EQ(
        source.pixelStructure.organization,
        KODI::VIDEO::VideoSourcePixelOrganization::RGB);

    EXPECT_FALSE(
        source.pixelStructure.chromaSubsampling.applicable);

    ASSERT_EQ(source.pixelStructure.planeCount, 3);
    ASSERT_EQ(source.pixelStructure.componentCount, 3);

    // FFmpeg component semantics remain logical RGB even though
    // GBRP stores those components in physical G/B/R plane order.
    EXPECT_EQ(
        source.pixelStructure.components[0].semantic,
        KODI::VIDEO::VideoSourceComponentSemantic::RED);
    EXPECT_EQ(
        source.pixelStructure.components[0].planeIndex,
        2);

    EXPECT_EQ(
        source.pixelStructure.components[1].semantic,
        KODI::VIDEO::VideoSourceComponentSemantic::GREEN);
    EXPECT_EQ(
        source.pixelStructure.components[1].planeIndex,
        0);

    EXPECT_EQ(
        source.pixelStructure.components[2].semantic,
        KODI::VIDEO::VideoSourceComponentSemantic::BLUE);
    EXPECT_EQ(
        source.pixelStructure.components[2].planeIndex,
        1);

    for (std::size_t plane = 0;
         plane < source.pixelStructure.planeCount;
         ++plane)
    {
      EXPECT_EQ(source.pixelStructure.planes[plane].componentCount,
                1);
      EXPECT_EQ(source.pixelStructure.planes[plane].widthShift,
                0);
      EXPECT_EQ(source.pixelStructure.planes[plane].heightShift,
                0);
    }

    CSoftwareFrameImporter importer{UploadApi()};
    const auto result =
        importer.Import(Request(fixture.picture));

    ASSERT_EQ(result.status,
              LibplaceboOperationStatus::SUCCESS)
        << "format=" << static_cast<int>(test.format);

    ASSERT_TRUE(result.imported.has_value());
    ASSERT_EQ(result.imported->layout.planes.size(), 3U);
    ASSERT_EQ(result.imported->planes.size(), 3U);
    ASSERT_EQ(g_upload.uploads.size(), 3U);

    EXPECT_EQ(result.imported->layout.sampleDepth,
              test.sampleDepth);
    EXPECT_EQ(result.imported->layout.storageDepth,
              test.storageDepth);
    EXPECT_EQ(result.imported->layout.bitShift, 0);

    // Physical GBRP plane order:
    //   plane 0 = G
    //   plane 1 = B
    //   plane 2 = R
    //
    // The libplacebo component map carries the logical channel identity,
    // so no importer-side plane reordering is necessary.
    EXPECT_EQ(
        result.imported->layout.planes[0].componentMapping[0],
        PL_CHANNEL_G);
    EXPECT_EQ(
        result.imported->layout.planes[1].componentMapping[0],
        PL_CHANNEL_B);
    EXPECT_EQ(
        result.imported->layout.planes[2].componentMapping[0],
        PL_CHANNEL_R);

    EXPECT_EQ(result.imported->planes[0].plane.component_mapping[0],
              PL_CHANNEL_G);
    EXPECT_EQ(result.imported->planes[1].plane.component_mapping[0],
              PL_CHANNEL_B);
    EXPECT_EQ(result.imported->planes[2].plane.component_mapping[0],
              PL_CHANNEL_R);
  }
}

TEST_F(SoftwareFrameImporterTest, NegativeStrideIsNormalizedAndMarkedFlipped)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8, 16, 8);
  fixture.buffer.SetPlane(0, fixture.y.data() + 7 * 16, -16);
  CSoftwareFrameImporter importer{UploadApi()};

  auto result = importer.Import(Request(fixture.picture));

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());
  EXPECT_TRUE(result.imported->planes.front().plane.flipped);
  ASSERT_EQ(g_upload.uploads.size(), 1U);
  EXPECT_EQ(g_upload.uploads.front().pixels, fixture.y.data());
  EXPECT_EQ(g_upload.uploads.front().row_stride, 16U);
}

TEST_F(SoftwareFrameImporterTest, InvalidAndUnsupportedInputsFailBeforeUpload)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_YUV420P);
  CSoftwareFrameImporter importer{UploadApi()};

  fixture.picture.sourceColorState.layout.decodedWidth = 0;
  EXPECT_EQ(importer.Import(Request(fixture.picture)).status,
            LibplaceboOperationStatus::UNSUPPORTED);
  fixture.picture.sourceColorState.layout.decodedWidth = 16;
  fixture.buffer.SetPlane(1, nullptr, 8);
  EXPECT_EQ(importer.Import(Request(fixture.picture)).status,
            LibplaceboOperationStatus::INVALID_REQUEST);
  fixture.buffer.SetPlane(1, fixture.u.data(), 0);
  EXPECT_EQ(importer.Import(Request(fixture.picture)).status,
            LibplaceboOperationStatus::INVALID_REQUEST);
  fixture.picture.sourceColorState.layout.kind =
      KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES;
  EXPECT_EQ(importer.Import(Request(fixture.picture)).status,
            LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_EQ(g_upload.uploadCalls, 0);
}

TEST_F(SoftwareFrameImporterTest, ContextMismatchAndFormatPreflightFailClosed)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  CSoftwareFrameImporter importer{UploadApi()};
  auto stale = Request(fixture.picture, 7);
  stale.backend = Backend(9);
  EXPECT_EQ(importer.Import(stale).status, LibplaceboOperationStatus::STALE_CONTEXT);

  LibplaceboUploadApi noFormat = UploadApi();
  noFormat.planeFindFormat = [](pl_gpu, int[4], const pl_plane_data*) -> pl_fmt { return nullptr; };
  CSoftwareFrameImporter unsupported{noFormat};
  EXPECT_EQ(unsupported.Import(Request(fixture.picture)).status,
            LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_EQ(g_upload.uploadCalls, 0);
}

TEST_F(SoftwareFrameImporterTest, PartialAndNonNullFailedUploadDestroyEveryCandidateTexture)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_NV12);
  g_upload.failUploadAt = 2;
  g_upload.leaveTextureOnFailure = true;
  CSoftwareFrameImporter importer{UploadApi()};

  auto result = importer.Import(Request(fixture.picture));

  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_FALSE(result.imported.has_value());
  EXPECT_EQ(g_upload.uploadCalls, 2);
  EXPECT_EQ(g_upload.destroyCalls, 2);
  EXPECT_EQ(fixture.buffer.syncStarts, fixture.buffer.syncEnds);
}

TEST_F(SoftwareFrameImporterTest, ExactSlotAttachAndRetirementOwnTexturesWithoutSnapshotOwnership)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_NV12);
  CSoftwareFrameImporter importer{UploadApi()};
  auto result = importer.Import(Request(fixture.picture));
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported.has_value());

  CLibplaceboRendererSlots slots(1);
  const auto resources =
      PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(),
                                         *result.imported, importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  auto snapshot = slots.Snapshot(slot.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().state, RendererResourceLifecycleState::IMPORTED);
  EXPECT_EQ(snapshot->resourceStates.front().importedImages.size(), 2U);
  ASSERT_EQ(slots.Retire(slot.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.TerminalizeResource(slot.handle, resources.primary, Context()),
            RendererSlotTransitionStatus::PENDING_IMPORTED_RESOURCE);
  EXPECT_EQ(slots.RetireImportedResource(slot.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_FALSE(slots.Snapshot(slot.handle).has_value());
  EXPECT_EQ(g_upload.destroyCalls, 2);
}

TEST_F(SoftwareFrameImporterTest, StaleContextCannotDestroyImportedTextureThroughReplacementGpu)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  CSoftwareFrameImporter importer{UploadApi()};
  auto result = importer.Import(Request(fixture.picture));
  ASSERT_TRUE(result.imported.has_value());
  CLibplaceboRendererSlots slots(1);
  const auto resources =
      PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(),
                                         *result.imported, importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(slot.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(slot.handle, resources.primary, Backend(9), importer),
            RendererSlotTransitionStatus::STALE_CONTEXT);
  EXPECT_EQ(g_upload.destroyCalls, 0);
  EXPECT_TRUE(slots.Snapshot(slot.handle).has_value());
}

TEST_F(SoftwareFrameImporterTest, StaleBackendCannotDestroyUnattachedCandidateThroughReplacementGpu)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  CSoftwareFrameImporter importer{UploadApi()};
  auto candidate = importer.Import(Request(fixture.picture));
  ASSERT_TRUE(candidate.imported.has_value());
  CLibplaceboRendererSlots slots(1);
  const auto resources =
      PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_TRUE(slot.IsAccepted());

  EXPECT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(),
                                         *candidate.imported, importer, Backend(9)),
            RendererSlotImportStatus::STALE_CONTEXT);
  EXPECT_EQ(g_upload.destroyCalls, 0);
  EXPECT_TRUE(candidate.imported->HasValidPlanes());
  EXPECT_EQ(importer.Retire(*candidate.imported, Backend()), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(g_upload.destroyCalls, 1);
}

TEST_F(SoftwareFrameImporterTest,
       StaleSlotAttachmentDestroysCandidateWithoutMutatingNewerIncarnation)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  CSoftwareFrameImporter importer{UploadApi()};
  auto candidate = importer.Import(Request(fixture.picture));
  ASSERT_TRUE(candidate.imported.has_value());

  CLibplaceboRendererSlots slots(1);
  const auto firstResources =
      PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
  const auto first = slots.ReserveCurrentExecution(firstResources, Context());
  ASSERT_EQ(slots.Retire(first.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  ASSERT_EQ(slots.TerminalizeResource(first.handle, firstResources.primary, Context()),
            RendererSlotTransitionStatus::ACCEPTED);
  const auto currentResources = PresentationResourceSet::SinglePrimary({3, 6, 7}, {2, 13});
  const auto current = slots.ReserveCurrentExecution(currentResources, Context());
  ASSERT_TRUE(current.IsAccepted());

  EXPECT_EQ(slots.AttachImportedResource(first.handle, firstResources.primary, Context(),
                                         *candidate.imported, importer, Backend()),
            RendererSlotImportStatus::STALE_SLOT);
  EXPECT_EQ(g_upload.destroyCalls, 1);
  const auto snapshot = slots.Snapshot(current.handle);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().state, RendererResourceLifecycleState::NOT_IMPORTED);
}

TEST_F(SoftwareFrameImporterTest, RepeatedImportedRetirementDoesNotDoubleDestroy)
{
  PictureFixture fixture;
  fixture.Configure(AV_PIX_FMT_GRAY8);
  CSoftwareFrameImporter importer{UploadApi()};
  auto candidate = importer.Import(Request(fixture.picture));
  ASSERT_TRUE(candidate.imported.has_value());
  CLibplaceboRendererSlots slots(1);
  const auto resources =
      PresentationResourceSet::SinglePrimary(PresentationIdentity(), PrimaryHandle());
  const auto slot = slots.ReserveCurrentExecution(resources, Context());
  ASSERT_EQ(slots.AttachImportedResource(slot.handle, resources.primary, Context(),
                                         *candidate.imported, importer, Backend()),
            RendererSlotImportStatus::ACCEPTED);
  ASSERT_EQ(slots.Retire(slot.handle, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(slots.RetireImportedResource(slot.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(g_upload.destroyCalls, 1);
  EXPECT_EQ(slots.RetireImportedResource(slot.handle, resources.primary, Backend(), importer),
            RendererSlotTransitionStatus::STALE_SLOT);
  EXPECT_EQ(g_upload.destroyCalls, 1);
}


// FORMAT-NEGOTIATION-01 mapper capability tests

TEST(TestSoftwareFrameImporterCapability, DescribesPlanar422And444StorageExactly)
{
  const auto yuv422p10 =
      KODI::VIDEO::LIBPLACEBO::DescribeSoftwareFormatCapability(AV_PIX_FMT_YUV422P10);
  ASSERT_TRUE(yuv422p10.has_value());
  EXPECT_EQ(yuv422p10->pixelFormat, AV_PIX_FMT_YUV422P10);
  EXPECT_EQ(yuv422p10->planeCount, 3);
  EXPECT_EQ(yuv422p10->sampleDepth, 10);
  EXPECT_EQ(yuv422p10->storageDepth, 16);
  EXPECT_EQ(yuv422p10->bitShift, 0);

  const auto yuv444p12 =
      KODI::VIDEO::LIBPLACEBO::DescribeSoftwareFormatCapability(AV_PIX_FMT_YUV444P12);
  ASSERT_TRUE(yuv444p12.has_value());
  EXPECT_EQ(yuv444p12->pixelFormat, AV_PIX_FMT_YUV444P12);
  EXPECT_EQ(yuv444p12->planeCount, 3);
  EXPECT_EQ(yuv444p12->sampleDepth, 12);
  EXPECT_EQ(yuv444p12->storageDepth, 16);
  EXPECT_EQ(yuv444p12->bitShift, 0);
}

TEST(TestSoftwareFrameImporterCapability, RejectsHardwareTransportAsSoftwareCapability)
{
  EXPECT_FALSE(
      KODI::VIDEO::LIBPLACEBO::DescribeSoftwareFormatCapability(AV_PIX_FMT_VAAPI).has_value());
  EXPECT_FALSE(
      KODI::VIDEO::LIBPLACEBO::DescribeSoftwareFormatCapability(AV_PIX_FMT_NONE).has_value());
}

TEST(TestSoftwareFrameImporterCapability, AdvertisesMapperQualifiedPlanar422And444Candidates)
{
  const auto formats = KODI::VIDEO::LIBPLACEBO::GetMapperQualifiedSoftwareFormats();

  const auto contains = [&formats](AVPixelFormat expected)
  {
    for (const AVPixelFormat format : formats)
    {
      if (format == expected)
        return true;
    }
    return false;
  };

  // Existing baseline remains represented.
  EXPECT_TRUE(contains(AV_PIX_FMT_YUV420P));
  EXPECT_TRUE(contains(AV_PIX_FMT_YUV420P10));
  EXPECT_TRUE(contains(AV_PIX_FMT_YUV420P12));

  // Newly reachable planar families.
  EXPECT_TRUE(contains(AV_PIX_FMT_YUV422P));
  EXPECT_TRUE(contains(AV_PIX_FMT_YUV422P10));
  EXPECT_TRUE(contains(AV_PIX_FMT_YUV422P12));

  EXPECT_TRUE(contains(AV_PIX_FMT_YUV444P));
  EXPECT_TRUE(contains(AV_PIX_FMT_YUV444P10));
  EXPECT_TRUE(contains(AV_PIX_FMT_YUV444P12));
}
