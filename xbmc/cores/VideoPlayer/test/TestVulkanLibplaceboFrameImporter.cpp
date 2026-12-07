/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#define PL_LIBAV_IMPLEMENTATION 0
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/SecondaryVideoContributor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboFrameImporter.h"

extern "C"
{
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vulkan.h>
#include <libavutil/mem.h>
#include <libavutil/pixfmt.h>
}

#include <memory>
#include <utility>

#include <gtest/gtest.h>

using namespace KODI::RENDERING;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
constexpr GraphicsExecutionContextIdentity ExecutionContext{GraphicsBackendType::VULKAN,
                                                            GraphicsPhysicalDeviceIdentity{11}, 23};
constexpr LibplaceboExecutionDomain ExecutionDomain{
    LibplaceboExecutionDomainKind::EXPLICIT_DEVICE_QUEUE, 31};

class TestImporterBackend final : public ILibplaceboBackend
{
public:
  explicit TestImporterBackend(LibplaceboBackendSnapshot snapshot) : snapshot(snapshot) {}

  LibplaceboBackendSnapshot Snapshot() const override { return snapshot; }
  LibplaceboBackendExecutionLease AcquireExecutionLease(
      const GraphicsExecutionContextIdentity& expectedContext,
      const LibplaceboExecutionDomain& expectedDomain) const override
  {
    ++acquireCalls;
    if (leaseStatus != LibplaceboExecutionLeaseStatus::ACCEPTED)
      return {snapshot.executionContext, snapshot.executionDomain, leaseStatus};
    if (snapshot.executionContext != expectedContext || snapshot.executionDomain != expectedDomain)
      return {snapshot.executionContext, snapshot.executionDomain,
              LibplaceboExecutionLeaseStatus::STALE_CONTEXT};
    return {snapshot.executionContext, snapshot.executionDomain,
            LibplaceboExecutionLeaseStatus::ACCEPTED};
  }
  void Shutdown() override {}

  LibplaceboBackendSnapshot snapshot;
  mutable int acquireCalls{};
  LibplaceboExecutionLeaseStatus leaseStatus{LibplaceboExecutionLeaseStatus::ACCEPTED};
};

VkInstance HandleInstance(uintptr_t value)
{
  return reinterpret_cast<VkInstance>(value);
}

VkPhysicalDevice HandlePhysicalDevice(uintptr_t value)
{
  return reinterpret_cast<VkPhysicalDevice>(value);
}

VkDevice HandleDevice(uintptr_t value)
{
  return reinterpret_cast<VkDevice>(value);
}

struct ApiCalls
{
  int map{};
  int unmap{};
  int getVulkan{};
  bool mapSucceeds{true};
  bool produceValidPlane{true};
  bool produceSynchronization{true};
  bool mapDovi{};
  pl_vulkan vulkan{};
  pl_tex texture{};
} calls;

bool MapAvFrame(pl_gpu, pl_frame* mapped, const pl_avframe_params* params)
{
  ++calls.map;
  calls.mapDovi = params->map_dovi;
  if (!calls.mapSucceeds)
    return false;

  if (calls.produceSynchronization)
  {
    mapped->acquire = [](pl_gpu, pl_frame*) { return true; };
    mapped->release = [](pl_gpu, pl_frame*) {};
    mapped->user_data = &calls;
  }
  mapped->num_planes = 1;
  mapped->repr.bits.sample_depth = 8;
  mapped->repr.bits.color_depth = 8;
  mapped->repr.bits.bit_shift = 0;
  if (calls.produceValidPlane)
  {
    mapped->planes[0].texture = calls.texture;
    mapped->planes[0].components = 1;
  }
  return true;
}

void UnmapAvFrame(pl_gpu, pl_frame*)
{
  ++calls.unmap;
}

pl_vulkan GetVulkan(pl_gpu)
{
  ++calls.getVulkan;
  return calls.vulkan;
}

void FreeBuffer(void*, uint8_t* data)
{
  av_free(data);
}

void FreeDeviceContext(void*, uint8_t* data)
{
  auto* device = reinterpret_cast<AVHWDeviceContext*>(data);
  av_freep(&device->hwctx);
  av_free(data);
}

void FreeFramesContext(void*, uint8_t* data)
{
  auto* frames = reinterpret_cast<AVHWFramesContext*>(data);
  av_buffer_unref(&frames->device_ref);
  av_freep(&frames->hwctx);
  av_free(data);
}

struct VulkanFrameFixture
{
  bool Initialize()
  {
    calls = {};
    calls.vulkan = &m_vulkan;
    calls.texture = &m_texture;

    m_vulkan.instance = HandleInstance(0x101);
    m_vulkan.phys_device = HandlePhysicalDevice(0x202);
    m_vulkan.device = HandleDevice(0x303);

    m_texture.params.w = 64;
    m_texture.params.h = 32;

    auto* device = static_cast<AVHWDeviceContext*>(av_mallocz(sizeof(AVHWDeviceContext)));
    auto* deviceVk = static_cast<AVVulkanDeviceContext*>(av_mallocz(sizeof(AVVulkanDeviceContext)));
    if (!device || !deviceVk)
    {
      av_free(device);
      av_free(deviceVk);
      return false;
    }
    device->type = AV_HWDEVICE_TYPE_VULKAN;
    device->hwctx = deviceVk;
    deviceVk->inst = m_vulkan.instance;
    deviceVk->phys_dev = m_vulkan.phys_device;
    deviceVk->act_dev = m_vulkan.device;
    m_deviceRef = av_buffer_create(reinterpret_cast<uint8_t*>(device), sizeof(AVHWDeviceContext),
                                   FreeDeviceContext, nullptr, 0);
    if (!m_deviceRef)
    {
      FreeDeviceContext(nullptr, reinterpret_cast<uint8_t*>(device));
      return false;
    }

    auto* frames = static_cast<AVHWFramesContext*>(av_mallocz(sizeof(AVHWFramesContext)));
    auto* framesVk = static_cast<AVVulkanFramesContext*>(av_mallocz(sizeof(AVVulkanFramesContext)));
    if (!frames || !framesVk)
    {
      av_free(frames);
      av_free(framesVk);
      return false;
    }
    frames->device_ref = av_buffer_ref(m_deviceRef);
    frames->format = AV_PIX_FMT_VULKAN;
    frames->width = 64;
    frames->height = 32;
    frames->hwctx = framesVk;
    framesVk->format[0] = VK_FORMAT_R8_UNORM;
    m_framesRef = av_buffer_create(reinterpret_cast<uint8_t*>(frames), sizeof(AVHWFramesContext),
                                   FreeFramesContext, nullptr, 0);
    if (!m_framesRef)
    {
      FreeFramesContext(nullptr, reinterpret_cast<uint8_t*>(frames));
      return false;
    }

    m_vkFrame = static_cast<AVVkFrame*>(av_mallocz(sizeof(AVVkFrame)));
    if (!m_vkFrame)
      return false;
    m_vkFrame->img[0] = reinterpret_cast<VkImage>(uintptr_t{0x404});
    m_vkFrameRef = av_buffer_create(reinterpret_cast<uint8_t*>(m_vkFrame), sizeof(AVVkFrame),
                                    FreeBuffer, nullptr, 0);
    if (!m_vkFrameRef)
    {
      FreeBuffer(nullptr, reinterpret_cast<uint8_t*>(m_vkFrame));
      m_vkFrame = nullptr;
      return false;
    }

    m_frame = av_frame_alloc();
    if (!m_frame)
      return false;
    m_frame->format = AV_PIX_FMT_VULKAN;
    m_frame->width = 64;
    m_frame->height = 32;
    m_frame->hw_frames_ctx = av_buffer_ref(m_framesRef);
    m_frame->buf[0] = av_buffer_ref(m_vkFrameRef);
    m_frame->data[0] = reinterpret_cast<uint8_t*>(m_vkFrame);
    if (!m_frame->hw_frames_ctx || !m_frame->buf[0])
      return false;

    picture = KODI::RENDERING::VULKAN::DECODE::VulkanDecodedPicture::Retain(m_frame);
    if (!picture)
      return false;

    m_gpu = reinterpret_cast<pl_gpu>(uintptr_t{0x505});
    backend = {reinterpret_cast<pl_log>(uintptr_t{0x606}),
               m_gpu,
               ExecutionContext,
               LibplaceboBackendCapabilities{},
               true,
               ExecutionDomain};
    request.picture = picture;
    request.resource = PresentationResourceLease::Primary({2, 41});
    request.expectedExecutionContext = ExecutionContext;
    request.backend = backend;
    request.executionLease = {ExecutionContext, ExecutionDomain,
                              LibplaceboExecutionLeaseStatus::ACCEPTED};
    sourcePicture.vulkanDecodedPicture = picture;
    genericRequest.picture = &sourcePicture;
    genericRequest.resource = request.resource;
    genericRequest.expectedExecutionContext = ExecutionContext;
    genericRequest.backend = backend;
    genericImporter = std::make_unique<CVulkanLibplaceboFrameImporter>(
        importerBackend, m_gpu, ExecutionContext,
        VulkanLibplaceboFrameImportApi{MapAvFrame, UnmapAvFrame, GetVulkan});
    importer = std::make_unique<CVulkanLibplaceboFrameImporter>(
        m_gpu, ExecutionContext,
        VulkanLibplaceboFrameImportApi{MapAvFrame, UnmapAvFrame, GetVulkan});
    return true;
  }

  ~VulkanFrameFixture()
  {
    picture.reset();
    av_frame_free(&m_frame);
    av_buffer_unref(&m_vkFrameRef);
    av_buffer_unref(&m_framesRef);
    av_buffer_unref(&m_deviceRef);
  }

  AVVulkanDeviceContext& FrameDevice()
  {
    auto* frames = reinterpret_cast<AVHWFramesContext*>(m_frame->hw_frames_ctx->data);
    auto* device = reinterpret_cast<AVHWDeviceContext*>(frames->device_ref->data);
    return *static_cast<AVVulkanDeviceContext*>(device->hwctx);
  }

  pl_gpu m_gpu{};
  VideoPicture sourcePicture;
  AVBufferRef* m_deviceRef{};
  AVBufferRef* m_framesRef{};
  AVBufferRef* m_vkFrameRef{};
  AVFrame* m_frame{};
  AVVkFrame* m_vkFrame{};
  pl_vulkan_t m_vulkan{};
  pl_tex_t m_texture{};
  std::shared_ptr<KODI::RENDERING::VULKAN::DECODE::VulkanDecodedPicture> picture;
  LibplaceboBackendSnapshot backend;
  TestImporterBackend importerBackend{LibplaceboBackendSnapshot{
      reinterpret_cast<pl_log>(uintptr_t{0x606}), reinterpret_cast<pl_gpu>(uintptr_t{0x505}),
      ExecutionContext, LibplaceboBackendCapabilities{}, true, ExecutionDomain}};
  LibplaceboFrameImportRequest genericRequest;
  VulkanLibplaceboFrameImportRequest request;
  std::unique_ptr<CVulkanLibplaceboFrameImporter> genericImporter;
  std::unique_ptr<CVulkanLibplaceboFrameImporter> importer;
};

LibplaceboSecondaryContributorImportRequest MakeSecondaryRequest(VulkanFrameFixture& fixture)
{
  auto created = SecondaryVideoContributorFrame::Create(
      {71, 5}, OwnedSecondaryVideoContributorFrame{av_frame_clone(fixture.picture->Frame())},
      {}, std::nullopt, 3);
  EXPECT_TRUE(created.IsCreated());
  if (!created.IsCreated())
    return {};
  return {std::make_shared<const SecondaryVideoContributorFrame>(std::move(*created.contributor)),
          {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt,
           PresentationResourceLeaseIdentity{71, 3}}, ExecutionContext, fixture.backend};
}

TEST(VulkanLibplaceboFrameImporter, SecondaryVulkanMappingRetainsExactContributorUntilRetirement)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  auto request = MakeSecondaryRequest(fixture);
  ASSERT_TRUE(request.IsStructurallyValid());
  std::weak_ptr<const SecondaryVideoContributorFrame> owner = request.contributor;
  ILibplaceboFrameImporter& importer = *fixture.genericImporter;
  EXPECT_EQ(importer.CanImportSecondary(request), LibplaceboFrameImportAdmission::ACCEPTED);
  EXPECT_EQ(calls.map, 0);
  auto result = importer.ImportSecondary(request);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  EXPECT_EQ(result.imported->resource, request.resource);
  EXPECT_EQ(result.imported->importer, LibplaceboFrameImporterKind::VULKAN_FRAME);
  ASSERT_NE(result.imported->mappedFrame, nullptr);
  EXPECT_NE(result.imported->mappedFrame->acquire, nullptr);
  EXPECT_NE(result.imported->mappedFrame->release, nullptr);
  EXPECT_FALSE(calls.mapDovi);
  EXPECT_EQ(calls.map, 1);
  request.contributor.reset();
  EXPECT_FALSE(owner.expired());
  EXPECT_EQ(importer.Retire(*result.imported, fixture.backend), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(calls.unmap, 1);
  EXPECT_TRUE(owner.expired());
}

TEST(VulkanLibplaceboFrameImporter, SecondaryVulkanRejectsWrongLeaseAndDeviceBeforeMapping)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  auto request = MakeSecondaryRequest(fixture);
  ASSERT_TRUE(request.IsStructurallyValid());
  ILibplaceboFrameImporter& importer = *fixture.genericImporter;
  request.resource.auxiliaryIdentity->lifetimeGeneration = 4;
  EXPECT_EQ(importer.CanImportSecondary(request), LibplaceboFrameImportAdmission::INVALID_REQUEST);
  request.resource.auxiliaryIdentity->lifetimeGeneration = 3;
  fixture.FrameDevice().act_dev = HandleDevice(0x333);
  EXPECT_EQ(importer.CanImportSecondary(request), LibplaceboFrameImportAdmission::STALE_CONTEXT);
  EXPECT_EQ(calls.map, 0);
  EXPECT_EQ(calls.unmap, 0);
}

TEST(VulkanLibplaceboFrameImporter, SecondaryVulkanRejectsAndUnmapsMissingSynchronization)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  auto request = MakeSecondaryRequest(fixture);
  ASSERT_TRUE(request.IsStructurallyValid());
  calls.produceSynchronization = false;
  auto result = fixture.genericImporter->ImportSecondary(request);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_FALSE(result.imported);
  EXPECT_EQ(calls.map, 1);
  EXPECT_EQ(calls.unmap, 1);
}

TEST(VulkanLibplaceboFrameImporter, RejectsUnsupportedFormatBeforeMapping)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  const_cast<AVFrame*>(fixture.picture->Frame())->format = AV_PIX_FMT_YUV420P;

  const auto result = fixture.importer->Import(fixture.request);

  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE);
  EXPECT_FALSE(result.imported);
  EXPECT_EQ(calls.map, 0);
  EXPECT_EQ(calls.unmap, 0);
}

TEST(VulkanLibplaceboFrameImporter, GenericAdapterBuildsAndImportsSpecializedVulkanRequest)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  ILibplaceboFrameImporter& importer = *fixture.genericImporter;

  EXPECT_EQ(importer.Kind(), LibplaceboFrameImporterKind::VULKAN_FRAME);
  EXPECT_EQ(importer.CanImport(fixture.genericRequest), LibplaceboFrameImportAdmission::ACCEPTED);
  EXPECT_EQ(calls.map, 0);
  auto result = importer.Import(fixture.genericRequest);

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  EXPECT_EQ(fixture.importerBackend.acquireCalls, 2);
  EXPECT_EQ(calls.map, 1);
  EXPECT_EQ(calls.unmap, 0);
  EXPECT_EQ(calls.getVulkan, 2);
  EXPECT_EQ(result.imported->importer, LibplaceboFrameImporterKind::VULKAN_FRAME);
  ASSERT_NE(result.imported->mappedFrame, nullptr);
  ASSERT_EQ(result.imported->planes.size(), 1U);
  ASSERT_EQ(result.imported->images.size(), 1U);
  EXPECT_EQ(result.imported->planes[0].plane.texture, calls.texture);
  EXPECT_EQ(result.imported->planes[0].texture, calls.texture);
  EXPECT_EQ(result.imported->mappedFrame->planes[0].texture, calls.texture);

  EXPECT_EQ(importer.Retire(*result.imported, fixture.backend), LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(calls.unmap, 1);
}

TEST(VulkanLibplaceboFrameImporter, GenericAdapterRejectsUnavailableExecutionLeaseBeforeMapping)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  fixture.importerBackend.leaseStatus = LibplaceboExecutionLeaseStatus::STALE_CONTEXT;
  ILibplaceboFrameImporter& importer = *fixture.genericImporter;

  EXPECT_EQ(importer.CanImport(fixture.genericRequest),
            LibplaceboFrameImportAdmission::STALE_CONTEXT);
  const auto result = importer.Import(fixture.genericRequest);

  EXPECT_EQ(result.status, LibplaceboOperationStatus::STALE_CONTEXT);
  EXPECT_FALSE(result.imported);
  EXPECT_EQ(calls.map, 0);
  EXPECT_EQ(calls.unmap, 0);
  EXPECT_EQ(fixture.importerBackend.acquireCalls, 3);
}

TEST(VulkanLibplaceboFrameImporter, RejectsEachCanonicalVulkanIdentityMismatch)
{
  for (int mismatch = 0; mismatch < 3; ++mismatch)
  {
    VulkanFrameFixture fixture;
    ASSERT_TRUE(fixture.Initialize());
    auto& device = fixture.FrameDevice();
    if (mismatch == 0)
      device.inst = HandleInstance(0x111);
    else if (mismatch == 1)
      device.phys_dev = HandlePhysicalDevice(0x222);
    else
      device.act_dev = HandleDevice(0x333);

    const auto result = fixture.importer->Import(fixture.request);

    EXPECT_EQ(result.status, LibplaceboOperationStatus::STALE_CONTEXT) << mismatch;
    EXPECT_FALSE(result.imported) << mismatch;
    EXPECT_EQ(calls.map, 0) << mismatch;
    EXPECT_EQ(calls.unmap, 0) << mismatch;
  }
}

TEST(VulkanLibplaceboFrameImporter, TransfersOneMappedOwnerAndRetiresExplicitly)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());

  auto result = fixture.importer->Import(fixture.request);

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  EXPECT_EQ(calls.map, 1);
  EXPECT_EQ(calls.unmap, 0);

  auto movedResult = std::move(result);
  auto& imported = *movedResult.imported;
  EXPECT_EQ(calls.unmap, 0);
  EXPECT_EQ(imported.importer, LibplaceboFrameImporterKind::VULKAN_FRAME);
  EXPECT_EQ(imported.retirement,
            LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED);
  ASSERT_NE(imported.mappedFrame, nullptr);
  ASSERT_EQ(imported.planes.size(), 1U);
  ASSERT_EQ(imported.images.size(), 1U);
  EXPECT_EQ(imported.planes[0].plane.texture, imported.mappedFrame->planes[0].texture);
  EXPECT_EQ(imported.planes[0].texture, imported.mappedFrame->planes[0].texture);
  EXPECT_EQ(imported.mappedFrame->planes[0].texture, calls.texture);

  EXPECT_EQ(fixture.importer->Retire(imported, fixture.backend),
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(calls.unmap, 1);
  EXPECT_EQ(imported.mappedFrame, nullptr);
  EXPECT_TRUE(imported.planes.empty());
  EXPECT_TRUE(imported.images.empty());
  EXPECT_EQ(imported.retirement, LibplaceboImportedResourceRetirementObligation::NONE);
}

TEST(VulkanLibplaceboFrameImporter, RollsBackExactlyOnceWhenMappedShapeIsInvalid)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  calls.produceValidPlane = false;

  const auto result = fixture.importer->Import(fixture.request);

  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_FALSE(result.imported);
  EXPECT_EQ(calls.map, 1);
  EXPECT_EQ(calls.unmap, 1);
}

TEST(VulkanLibplaceboFrameImporter, RetirementReleasesOwnerWithInvalidBorrowedPlaneMetadata)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  auto result = fixture.importer->Import(fixture.request);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  auto& imported = *result.imported;
  ASSERT_NE(imported.mappedFrame, nullptr);
  imported.planes.clear();

  EXPECT_EQ(fixture.importer->Retire(imported, fixture.backend),
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(calls.unmap, 1);
  EXPECT_EQ(imported.mappedFrame, nullptr);
  EXPECT_EQ(imported.retirement, LibplaceboImportedResourceRetirementObligation::NONE);
}

TEST(VulkanLibplaceboFrameImporter, SecondRetirementDoesNotUnmapAgain)
{
  VulkanFrameFixture fixture;
  ASSERT_TRUE(fixture.Initialize());
  auto result = fixture.importer->Import(fixture.request);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.imported);
  auto& imported = *result.imported;

  EXPECT_EQ(fixture.importer->Retire(imported, fixture.backend),
            LibplaceboOperationStatus::SUCCESS);
  EXPECT_EQ(fixture.importer->Retire(imported, fixture.backend),
            LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(calls.unmap, 1);
}
} // namespace
