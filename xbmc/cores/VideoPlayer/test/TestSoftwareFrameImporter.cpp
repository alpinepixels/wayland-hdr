/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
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
  std::vector<pl_plane_data> uploads;
  std::vector<pl_tex> destroyed;
} g_upload;

pl_fmt FakeFindFormat(pl_gpu, int mapping[4], const pl_plane_data* data)
{
  ++g_upload.findCalls;
  for (int component = 0; component < 4; ++component)
    mapping[component] =
        data->component_size[component] != 0 ? data->component_map[component] : PL_CHANNEL_NONE;
  return reinterpret_cast<pl_fmt>(uintptr_t{1});
}

bool FakeUpload(pl_gpu, pl_plane* plane, pl_tex* texture, const pl_plane_data* data)
{
  ++g_upload.uploadCalls;
  g_upload.uploads.push_back(*data);
  *texture = reinterpret_cast<pl_tex>(static_cast<uintptr_t>(100 + g_upload.uploadCalls));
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
      *texture = nullptr;
    return false;
  }
  return true;
}

void FakeDestroy(pl_gpu, pl_tex* texture)
{
  ++g_upload.destroyCalls;
  g_upload.destroyed.push_back(*texture);
  *texture = nullptr;
}

LibplaceboUploadApi UploadApi()
{
  return {FakeFindFormat, FakeUpload, FakeDestroy};
}

GraphicsExecutionContextIdentity Context(uint64_t generation = 7)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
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
    picture.sourceColorState.layout.storageDepth =
        descriptor->comp[0].depth + descriptor->comp[0].shift;
    picture.sourceColorState.layout.packing = {
        picture.sourceColorState.layout.sampleDepth, picture.sourceColorState.layout.storageDepth,
        static_cast<uint8_t>(descriptor->comp[0].shift),
        descriptor->comp[0].shift == 0 ? KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED
                                       : KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED};
    picture.pixelFormat = format;
    for (int plane = 0; plane < picture.sourceColorState.layout.planeCount; ++plane)
    {
      const int planeWidth =
          plane > 0 && !(descriptor->flags & AV_PIX_FMT_FLAG_RGB)
              ? AV_CEIL_RSHIFT(static_cast<int>(width), descriptor->log2_chroma_w)
              : static_cast<int>(width);
      const int planeHeight =
          plane > 0 && !(descriptor->flags & AV_PIX_FMT_FLAG_RGB)
              ? AV_CEIL_RSHIFT(static_cast<int>(height), descriptor->log2_chroma_h)
              : static_cast<int>(height);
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
  return {&picture, PresentationResourceLease::Primary(PrimaryHandle()), Context(contextGeneration),
          Backend(contextGeneration)};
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
  EXPECT_TRUE(result.imported->HasOwnedPlanes());
  EXPECT_TRUE(result.imported->layout.IsStructurallyValid());
  EXPECT_EQ(result.imported->resource, PresentationResourceLease::Primary(PrimaryHandle()));
  EXPECT_EQ(fixture.buffer.syncStarts, 1);
  EXPECT_EQ(fixture.buffer.syncEnds, 1);
  EXPECT_EQ(fixture.pool->returns, 0);
  EXPECT_EQ(fixture.ReleaseOwner(), 1);
  EXPECT_TRUE(std::is_move_constructible_v<LibplaceboImportedResourceBundle>);
  EXPECT_FALSE(std::is_copy_constructible_v<LibplaceboImportedResourceBundle>);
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
  EXPECT_TRUE(candidate.imported->HasOwnedPlanes());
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
