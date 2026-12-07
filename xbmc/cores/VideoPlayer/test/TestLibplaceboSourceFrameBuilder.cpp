/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameBuilder.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameDescription.h"

#include <array>
#include <cstdint>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
GraphicsExecutionContextIdentity Context(uint64_t generation = 17)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

LibplaceboBackendSnapshot Backend(uint64_t generation = 17)
{
  return {reinterpret_cast<pl_log>(uintptr_t{1}),
          reinterpret_cast<pl_gpu>(uintptr_t{2}),
          Context(generation),
          {},
          true,
          {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation}};
}

VideoPictureIdentity Identity(uint64_t sequence = 3)
{
  return {2, sequence, 5};
}

bool AcquireMappedVulkanFrame(pl_gpu, pl_frame*)
{
  return true;
}

void ReleaseMappedVulkanFrame(pl_gpu, pl_frame*)
{
}

void* MappedVulkanFrameState()
{
  return reinterpret_cast<void*>(uintptr_t{0x1234});
}

RenderFrameHandle Handle(uint64_t generation = 11)
{
  return {1, generation};
}

VideoColorRenderRequest MakeRequest(AVPixelFormat format = AV_PIX_FMT_P010LE)
{
  VideoColorRenderRequest request;
  request.identity = Identity();
  request.handle = Handle();
  request.rendererGeneration = 7;
  request.rendererExecutionGeneration = 8;
  request.displayGeneration = 9;
  request.settingsGeneration = 10;
  const bool p010 = format == AV_PIX_FMT_P010LE;
  const bool yuv420p = format == AV_PIX_FMT_YUV420P;
  const uint8_t planeCount = yuv420p ? 3 : format == AV_PIX_FMT_GRAY8 ? 1 : 2;
  const uint8_t sampleDepth = p010 ? 10 : 8;
  const uint8_t storageDepth = p010 ? 16 : 8;
  const uint8_t bitShift = p010 ? 6 : 0;
  request.source.classification =
      p010 ? VideoSourceClassification::HDR10 : VideoSourceClassification::SDR;
  request.source.encoding =
      p010 ? VideoSourceColorEncoding{AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                                      VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT}
           : VideoSourceColorEncoding{AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                                      VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  request.source.layout.decodedWidth = 16;
  request.source.layout.decodedHeight = 8;
  request.source.layout.cropLeft = 1;
  request.source.layout.cropTop = 0;
  request.source.layout.cropRight = 1;
  request.source.layout.cropBottom = 0;
  request.source.layout.visibleWidth = 14;
  request.source.layout.visibleHeight = 8;
  request.source.layout.codedWidth = 16;
  request.source.layout.codedHeight = 8;
  request.source.layout.pixelFormat = format;
  request.source.layout.planeCount = planeCount;
  request.source.layout.sampleDepth = sampleDepth;
  request.source.layout.storageDepth = storageDepth;
  request.source.layout.packing = {
      sampleDepth, storageDepth, bitShift,
      p010 ? VideoSamplePacking::MSB_ALIGNED : VideoSamplePacking::LSB_ALIGNED};
  request.visibleCrop = {1, 0, 1, 0};
  request.importedLayout.packing = request.source.layout.packing;
  request.importedLayout.importedTextureCount = planeCount;
  request.importedLayout.libplaceboPlaneCount = planeCount;
  request.importedLayout.planes[0] = {1, 0, 0};
  if (planeCount == 2)
    request.importedLayout.planes[1] = {2, 1, 1};
  if (planeCount == 3)
  {
    request.importedLayout.planes[1] = {1, 1, 1};
    request.importedLayout.planes[2] = {1, 1, 1};
  }
  return request;
}

void ConfigureQualifiedNoNlqDolbyVision(VideoColorRenderRequest& request)
{
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  request.source.dolbyVision = {5,
                                9,
                                0,
                                true,
                                false,
                                DolbyVisionResidualRequirement::NONE,
                                DolbyVisionBaseLayerCompatibility::UNPROVEN};
  request.source.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {1, 2, 3}};
  auto& reshape = request.source.dolbyVisionReshape;
  reshape.status = DolbyVisionReshapeStatus::COMPLETE;
  reshape.baseLayerBitDepth = 10;
  reshape.enhancementLayerBitDepth = 10;
  reshape.outputBitDepth = 12;
  reshape.residualDisabled = true;
  reshape.nonlinearOffsets = {0.125, -0.25, 0.375};
  reshape.nonlinearMatrix = {1.0, 0.1, 0.2, 0.3, 1.1, 0.4, 0.5, 0.6, 1.2};
  reshape.linearMatrix = {0.9, 0.08, 0.07, 0.06, 0.8, 0.05, 0.04, 0.03, 0.7};
  for (auto& component : reshape.components)
  {
    component.pivots = {0.0, 1.0};
    DolbyVisionReshapePiece piece;
    piece.polynomial.order = 1;
    piece.polynomial.coefficients = {0.0, 1.0, 0.0};
    component.pieces.emplace_back(piece);
  }
  request.source.dolbyVisionLuminance = {true, 7, 3079, 0.758F, 0.321F};
  request.source.dolbyVisionSignal = {DolbyVisionSignalStatus::COMPLETE,
                                      0,
                                      0,
                                      2,
                                      0,
                                      0,
                                      0,
                                      12,
                                      2,
                                      0,
                                      1,
                                      42};
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.safeFallbackExecution = SafeFallbackExecution::NONE;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::REQUIRED;
  request.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
}

void ConfigureQualifiedProfile7Fel(VideoColorRenderRequest& request)
{
  ConfigureQualifiedNoNlqDolbyVision(request);
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  request.source.dolbyVision = {7,
                                9,
                                1,
                                true,
                                true,
                                DolbyVisionResidualRequirement::REQUIRED,
                                DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  auto& reshape = request.source.dolbyVisionReshape;
  reshape.residualDisabled = false;
  reshape.hasNlq = true;
  reshape.horizontalPartitions = 1;
  reshape.verticalPartitions = 1;
  reshape.nlqPivots = {1, 2};
  for (auto& component : reshape.nlq)
    component = {4, 2, 8, 6};
}

void ConfigureQualifiedProfile84HlgFallback(VideoColorRenderRequest& request)
{
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_4;
  request.source.encoding.transfer = AVCOL_TRC_ARIB_STD_B67;
  request.source.dolbyVision = {8,
                                9,
                                4,
                                true,
                                false,
                                DolbyVisionResidualRequirement::NONE,
                                DolbyVisionBaseLayerCompatibility::HLG_COMPATIBLE};
  request.source.dolbyVisionReshape = {};
  request.source.dolbyVisionLuminance = {};
  request.disposition = PolicyDisposition::SAFE_FALLBACK;
  request.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  request.safeFallbackExecution = SafeFallbackExecution::QUALIFIED_PROCESSING;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_SKIP;
  request.processing.toneMap = ToneMapMode::HLG_TO_SDR;
  request.processing.dynamicMetadata = DynamicMetadataMode::RETAIN_ONLY;
  request.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::REINHARD;
  request.processing.colorMap.toneMapParameter = 0.5;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.desiredOutput.renderTarget = {};
}

LibplaceboImportedResourceBundle MakeBundle(const VideoColorRenderRequest& request,
                                            const PresentationResourceLease& resource,
                                            const GraphicsExecutionContextIdentity& context,
                                            uint32_t decodedWidth = 16,
                                            uint32_t decodedHeight = 8,
                                            LibplaceboFrameImporterKind importer =
                                                LibplaceboFrameImporterKind::SOFTWARE)
{
  LibplaceboImportedResourceLayout layout;
  layout.sourceLayoutKind = request.source.layout.kind;
  layout.decodedWidth = decodedWidth;
  layout.decodedHeight = decodedHeight;
  layout.sampleDepth = request.source.layout.packing.sampleDepth;
  layout.storageDepth = request.source.layout.packing.storageDepth;
  layout.bitShift = request.source.layout.packing.bitShift;
  layout.planes = {{0, decodedWidth, decodedHeight, 1,
                    {PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}}};
  std::vector<LibplaceboImportedImageDescriptor> images{{0, decodedWidth, decodedHeight}};
  if (request.source.layout.planeCount == 2)
  {
    layout.planes.push_back({1, (decodedWidth + 1) / 2, (decodedHeight + 1) / 2, 2,
                             {PL_CHANNEL_CB, PL_CHANNEL_CR, PL_CHANNEL_NONE, PL_CHANNEL_NONE}});
    images.push_back({1, (decodedWidth + 1) / 2, (decodedHeight + 1) / 2});
  }
  else if (request.source.layout.planeCount == 3)
  {
    layout.planes.push_back({1, (decodedWidth + 1) / 2, (decodedHeight + 1) / 2, 1,
                             {PL_CHANNEL_CB, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}});
    layout.planes.push_back({2, (decodedWidth + 1) / 2, (decodedHeight + 1) / 2, 1,
                             {PL_CHANNEL_CR, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}});
    images.push_back({1, (decodedWidth + 1) / 2, (decodedHeight + 1) / 2});
    images.push_back({2, (decodedWidth + 1) / 2, (decodedHeight + 1) / 2});
  }
  LibplaceboImportedResourceBundle bundle{
      resource,
      context,
      importer,
      std::move(images),
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      std::move(layout)};
  for (std::size_t index = 0; index < bundle.images.size(); ++index)
  {
    LibplaceboImportedPlane plane;
    plane.descriptor = bundle.images[index];
    plane.texture = reinterpret_cast<pl_tex>(uintptr_t{100 + index});
    plane.plane.texture = plane.texture;
    plane.plane.components = bundle.layout.planes[index].componentCount;
    for (int component = 0; component < 4; ++component)
      plane.plane.component_mapping[component] =
          bundle.layout.planes[index].componentMapping[component];
    plane.plane.flipped = index == 1;
    bundle.planes.push_back(plane);
  }
  if (importer == LibplaceboFrameImporterKind::VULKAN_FRAME)
  {
    bundle.mappedFrame = std::make_unique<pl_frame>();
    *bundle.mappedFrame = {};
    bundle.mappedFrame->num_planes = static_cast<int>(bundle.planes.size());
    for (std::size_t index = 0; index < bundle.planes.size(); ++index)
      bundle.mappedFrame->planes[index] = bundle.planes[index].plane;
    bundle.mappedFrame->acquire = AcquireMappedVulkanFrame;
    bundle.mappedFrame->release = ReleaseMappedVulkanFrame;
    bundle.mappedFrame->user_data = MappedVulkanFrameState();
  }
  return bundle;
}

class CTrackingImporter final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override
  {
    return kind;
  }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override
  {
    return {LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
  }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot&) override
  {
    ++retireCalls;
    imported.planes.clear();
    imported.images.clear();
    return LibplaceboOperationStatus::SUCCESS;
  }
  int retireCalls{};
  LibplaceboFrameImporterKind kind{LibplaceboFrameImporterKind::SOFTWARE};
};

struct ImportedSlot
{
  VideoColorRenderRequest request;
  PresentationResourceSet resources;
  CLibplaceboRendererSlots slots{1};
  CTrackingImporter importer;
  RendererSlotHandle slot;

  explicit ImportedSlot(
      AVPixelFormat format = AV_PIX_FMT_P010LE, bool layered = false,
      LibplaceboFrameImporterKind importerKind = LibplaceboFrameImporterKind::SOFTWARE,
      uint32_t allocationWidth = 16, uint32_t allocationHeight = 8)
    : request(MakeRequest(format)),
      resources(PresentationResourceSet::SinglePrimary(request.identity, request.handle))
  {
    if (importerKind == LibplaceboFrameImporterKind::VULKAN_FRAME)
      request.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
    if (allocationWidth != 16 || allocationHeight != 8)
    {
      request.source.layout.decodedWidth = allocationWidth;
      request.source.layout.decodedHeight = allocationHeight;
      request.source.layout.codedWidth = allocationWidth;
      request.source.layout.codedHeight = allocationHeight;
      request.source.layout.visibleWidth = allocationWidth - request.source.layout.cropLeft -
                                           request.source.layout.cropRight;
      request.source.layout.visibleHeight = allocationHeight - request.source.layout.cropTop -
                                            request.source.layout.cropBottom;
      request.source.layout.pixelStructure =
          *DescribeVideoSourcePixelStructure(request.source.layout.pixelFormat);
    }
    importer.kind = importerKind;
    if (layered)
      resources.auxiliaryResources.push_back(
          {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt, {{71, 5}}});
    const auto reserved = layered ? slots.ReserveCurrentLayeredExecution(resources, Context())
                                  : slots.ReserveCurrentExecution(resources, Context());
    EXPECT_TRUE(reserved.IsAccepted());
    slot = reserved.handle;
    auto bundle = MakeBundle(request, resources.primary, Context(), allocationWidth, allocationHeight,
                             importerKind);
    EXPECT_EQ(slots.AttachImportedResource(slot, resources.primary, Context(), bundle, importer,
                                           Backend()),
              RendererSlotImportStatus::ACCEPTED);
    if (layered)
    {
      auto enhancement =
          MakeBundle(request, resources.auxiliaryResources.front(), Context(), 8, 4,
                     importerKind);
      EXPECT_EQ(slots.AttachImportedResource(slot, resources.auxiliaryResources.front(), Context(),
                                             enhancement, importer, Backend()),
                RendererSlotImportStatus::ACCEPTED);
    }
  }

  RendererSlotBorrowResult Borrow()
  {
    return slots.AcquireImportedResourceBorrow(slot, request.identity, resources.primary,
                                               Context());
  }

  RendererSlotBorrowResult BorrowEnhancement()
  {
    return slots.AcquireImportedResourceBorrow(slot, request.identity,
                                               resources.auxiliaryResources.front(), Context());
  }
};

DirectVideoExecutionAuthorization MakeCompatibleDolbyVisionBaseLayerFallback(
    VideoColorRenderRequest& request)
{
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  request.source.dolbyVision = {7,
                                9,
                                1,
                                true,
                                true,
                                DolbyVisionResidualRequirement::REQUIRED,
                                DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  request.source.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;

  DirectVideoExecutionAuthorization authorization;
  authorization.identity = request.identity;
  authorization.handle = request.handle;
  authorization.source = request.source;
  authorization.desiredOutput = request.desiredOutput;
  authorization.disposition = PolicyDisposition::SAFE_FALLBACK;
  authorization.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  authorization.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  authorization.reason = PolicyReason::DV_BASE_LAYER_FALLBACK;
  authorization.rendererGeneration = request.rendererGeneration;
  authorization.rendererExecutionGeneration = request.rendererExecutionGeneration;
  authorization.displayGeneration = request.displayGeneration;
  authorization.settingsGeneration = request.settingsGeneration;
  authorization.visibleCrop = request.visibleCrop;
  authorization.displayPeakLuminanceNits = 600.0F;
  return authorization;
}

LibplaceboFrameBuildResult BuildDirect(ImportedSlot& fixture,
                                       const DirectVideoExecutionAuthorization& authorization)
{
  auto borrowed = fixture.Borrow();
  EXPECT_TRUE(borrowed.IsAccepted());
  if (!borrowed.IsAccepted())
    return {};
  auto execution = QualifiedVideoExecution::Direct(authorization);
  return CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*borrowed.borrow), nullptr, &execution});
}
} // namespace

TEST(LibplaceboSourceFrameBuilderTest, PrimaryBorrowBuildsExactTwoPlaneTransientFrame)
{
  ImportedSlot fixture;
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  CLibplaceboSourceFrameBuilder builder;
  auto result = builder.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  ASSERT_TRUE(result.prepared.has_value());
  ASSERT_EQ(result.prepared->Frames().size(), 1U);
  const auto& frame = result.prepared->Frames().front();
  EXPECT_EQ(result.prepared->Identity().epoch, fixture.request.identity.epoch);
  EXPECT_EQ(result.prepared->Identity().sequence, fixture.request.identity.sequence);
  EXPECT_EQ(result.prepared->Identity().timelineGeneration,
            fixture.request.identity.timelineGeneration);
  EXPECT_EQ(frame.Slot(), fixture.slot);
  EXPECT_EQ(frame.Resource(), fixture.resources.primary);
  EXPECT_EQ(frame.ExecutionContext(), Context());
  EXPECT_EQ(frame.Frame().num_planes, 2);
  EXPECT_EQ(frame.Frame().planes[0].texture, frame.Imported().planes[0].texture);
  EXPECT_EQ(frame.Frame().planes[1].texture, frame.Imported().planes[1].texture);
  EXPECT_TRUE(frame.Frame().planes[1].flipped);
  EXPECT_EQ(frame.Frame().acquire, nullptr);
  EXPECT_EQ(frame.Frame().release, nullptr);
  EXPECT_EQ(frame.Frame().field, PL_FIELD_NONE);
  EXPECT_EQ(frame.Frame().first_field, PL_FIELD_NONE);
  EXPECT_EQ(frame.Frame().prev, nullptr);
  EXPECT_EQ(frame.Frame().next, nullptr);
  EXPECT_EQ(frame.Frame().repr.sys, PL_COLOR_SYSTEM_BT_2020_NC);
  EXPECT_EQ(frame.Frame().repr.levels, PL_COLOR_LEVELS_LIMITED);
  EXPECT_EQ(frame.Frame().color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(frame.Frame().crop.x0, 1.0F);
  EXPECT_EQ(frame.Frame().crop.x1, 15.0F);
  EXPECT_EQ(fixture.importer.retireCalls, 0);
}

TEST(LibplaceboSourceFrameBuilderTest, VulkanMappedFrameContractSurvivesSourceDescription)
{
  ImportedSlot fixture(AV_PIX_FMT_P010LE, false,
                       LibplaceboFrameImporterKind::VULKAN_FRAME);
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());
  const auto* mappedFrame = borrowed.borrow->Bundle().mappedFrame.get();
  ASSERT_NE(mappedFrame, nullptr);

  auto result = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  const auto& prepared = result.prepared->Frames().front();
  const auto& source = prepared.Frame();
  EXPECT_EQ(source.acquire, mappedFrame->acquire);
  EXPECT_EQ(source.release, mappedFrame->release);
  EXPECT_EQ(source.user_data, mappedFrame->user_data);
  ASSERT_EQ(source.num_planes, mappedFrame->num_planes);
  EXPECT_EQ(source.planes[0].texture, mappedFrame->planes[0].texture);
  EXPECT_EQ(source.planes[1].texture, mappedFrame->planes[1].texture);
  EXPECT_EQ(source.planes[1].flipped, mappedFrame->planes[1].flipped);

  // Kodi's normalized semantic description still overrides mapped metadata.
  EXPECT_EQ(source.repr.sys, PL_COLOR_SYSTEM_BT_2020_NC);
  EXPECT_EQ(source.repr.levels, PL_COLOR_LEVELS_LIMITED);
  EXPECT_EQ(source.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(source.crop.x0, 1.0F);
  EXPECT_EQ(source.crop.x1, 15.0F);

  // The transient source does not retire or take ownership of the mapping.
  EXPECT_EQ(fixture.importer.retireCalls, 0);
  EXPECT_EQ(prepared.Imported().mappedFrame.get(), mappedFrame);
}

TEST(LibplaceboSourceFrameBuilderTest, VaapiKeepsCopiedPlaneAndCallbackBehavior)
{
  ImportedSlot fixture(AV_PIX_FMT_P010LE, false, LibplaceboFrameImporterKind::VAAPI);
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());
  auto result = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  const auto& source = result.prepared->Frames().front().Frame();
  EXPECT_EQ(source.planes[0].texture, result.prepared->Frames().front().Imported().planes[0].texture);
  EXPECT_EQ(source.acquire, nullptr);
  EXPECT_EQ(source.release, nullptr);
  EXPECT_EQ(fixture.importer.retireCalls, 0);
}


TEST(LibplaceboSourceFrameBuilderTest,
     ExactBobFieldRealizationMapsPhysicalAndTemporalParity)
{
  // TFF, first scheduler pass.
  {
    ImportedSlot fixture;
    auto borrowed = fixture.Borrow();
    ASSERT_TRUE(borrowed.IsAccepted());

    CLibplaceboSourceFrameBuilder builder;
    const auto result = builder.BuildPrimary(
        {std::move(*borrowed.borrow),
         &fixture.request,
         nullptr,
         {RendererFieldSelection::TOP, RendererFieldPass::FIELD0}});

    ASSERT_TRUE(result.IsSuccess());
    const auto& frame = result.prepared->Frames().front().Frame();
    EXPECT_EQ(frame.field, PL_FIELD_TOP);
    EXPECT_EQ(frame.first_field, PL_FIELD_TOP);
    EXPECT_EQ(frame.prev, nullptr);
    EXPECT_EQ(frame.next, nullptr);
  }

  // TFF, second scheduler pass.
  {
    ImportedSlot fixture;
    auto borrowed = fixture.Borrow();
    ASSERT_TRUE(borrowed.IsAccepted());

    CLibplaceboSourceFrameBuilder builder;
    const auto result = builder.BuildPrimary(
        {std::move(*borrowed.borrow),
         &fixture.request,
         nullptr,
         {RendererFieldSelection::BOTTOM, RendererFieldPass::FIELD1}});

    ASSERT_TRUE(result.IsSuccess());
    const auto& frame = result.prepared->Frames().front().Frame();
    EXPECT_EQ(frame.field, PL_FIELD_BOTTOM);
    EXPECT_EQ(frame.first_field, PL_FIELD_TOP);
  }

  // BFF, first scheduler pass.
  {
    ImportedSlot fixture;
    auto borrowed = fixture.Borrow();
    ASSERT_TRUE(borrowed.IsAccepted());

    CLibplaceboSourceFrameBuilder builder;
    const auto result = builder.BuildPrimary(
        {std::move(*borrowed.borrow),
         &fixture.request,
         nullptr,
         {RendererFieldSelection::BOTTOM, RendererFieldPass::FIELD0}});

    ASSERT_TRUE(result.IsSuccess());
    const auto& frame = result.prepared->Frames().front().Frame();
    EXPECT_EQ(frame.field, PL_FIELD_BOTTOM);
    EXPECT_EQ(frame.first_field, PL_FIELD_BOTTOM);
  }

  // BFF, second scheduler pass.
  {
    ImportedSlot fixture;
    auto borrowed = fixture.Borrow();
    ASSERT_TRUE(borrowed.IsAccepted());

    CLibplaceboSourceFrameBuilder builder;
    const auto result = builder.BuildPrimary(
        {std::move(*borrowed.borrow),
         &fixture.request,
         nullptr,
         {RendererFieldSelection::TOP, RendererFieldPass::FIELD1}});

    ASSERT_TRUE(result.IsSuccess());
    const auto& frame = result.prepared->Frames().front().Frame();
    EXPECT_EQ(frame.field, PL_FIELD_TOP);
    EXPECT_EQ(frame.first_field, PL_FIELD_BOTTOM);
  }
}

TEST(LibplaceboSourceFrameBuilderTest,
     UnorderedPhysicalFieldFailsClosedBeforeLibplaceboExecution)
{
  for (const auto field :
       {RendererFieldSelection::TOP, RendererFieldSelection::BOTTOM})
  {
    ImportedSlot fixture;
    auto borrowed = fixture.Borrow();
    ASSERT_TRUE(borrowed.IsAccepted());

    CLibplaceboSourceFrameBuilder builder;
    const auto result = builder.BuildPrimary(
        {std::move(*borrowed.borrow),
         &fixture.request,
         nullptr,
         {field, RendererFieldPass::FRAME}});

    EXPECT_EQ(result.status,
              LibplaceboFrameBuildStatus::UNSUPPORTED_FIELD_REALIZATION);
    EXPECT_FALSE(result.prepared.has_value());
  }
}

TEST(LibplaceboSourceFrameBuilderTest, OneAndThreePlaneResourcesRemainOneLogicalPresentation)
{
  for (const auto format : {AV_PIX_FMT_GRAY8, AV_PIX_FMT_NV12, AV_PIX_FMT_YUV420P})
  {
    ImportedSlot fixture{format};
    auto borrowed = fixture.Borrow();
    ASSERT_TRUE(borrowed.IsAccepted());
    CLibplaceboSourceFrameBuilder builder;
    auto result = builder.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});
    ASSERT_TRUE(result.IsSuccess());
    ASSERT_EQ(result.prepared->Frames().size(), 1U);
    EXPECT_EQ(result.prepared->Frames().front().Frame().num_planes, format == AV_PIX_FMT_GRAY8 ? 1
                                                                    : format == AV_PIX_FMT_YUV420P
                                                                        ? 3
                                                                        : 2);
    EXPECT_EQ(result.prepared->Frames().front().Resource(), fixture.resources.primary);
  }
}

TEST(LibplaceboSourceFrameBuilderTest, RetiringImportedResourceDefersDestructionUntilFinalBorrow)
{
  ImportedSlot fixture;
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());
  auto guard = std::move(*borrowed.borrow);

  ASSERT_EQ(fixture.slots.Retire(fixture.slot, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(fixture.slots.RetireImportedResource(fixture.slot, fixture.resources.primary, Backend(),
                                                 fixture.importer),
            RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW);
  auto snapshot = fixture.slots.Snapshot(fixture.slot);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_TRUE(snapshot->resourceStates.front().retirementRequested);
  EXPECT_EQ(snapshot->resourceStates.front().activeBorrows, 1U);

  guard.Reset();
  EXPECT_EQ(fixture.slots.RetireImportedResource(fixture.slot, fixture.resources.primary, Backend(),
                                                 fixture.importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(fixture.importer.retireCalls, 1);
}

TEST(LibplaceboSourceFrameBuilderTest, StaleAndRetiringResourcesCannotBuildNewFrame)
{
  ImportedSlot fixture;
  EXPECT_EQ(fixture.slots
                .AcquireImportedResourceBorrow(fixture.slot, Identity(99),
                                               fixture.resources.primary, Context())
                .status,
            RendererSlotBorrowStatus::STALE_PRESENTATION);
  EXPECT_EQ(fixture.slots
                .AcquireImportedResourceBorrow(fixture.slot, fixture.request.identity,
                                               fixture.resources.primary, Context(18))
                .status,
            RendererSlotBorrowStatus::STALE_CONTEXT);
  ASSERT_EQ(fixture.slots.Retire(fixture.slot, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(fixture.Borrow().status, RendererSlotBorrowStatus::RETIRING);
}

TEST(LibplaceboSourceFrameBuilderTest, LayoutMismatchFailsWithoutRetiringImportedTextures)
{
  ImportedSlot fixture;
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());
  fixture.request.importedLayout.packing.bitShift = 5;

  CLibplaceboSourceFrameBuilder builder;
  const auto result = builder.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_LAYOUT);
  EXPECT_EQ(fixture.importer.retireCalls, 0);
  const auto snapshot = fixture.slots.Snapshot(fixture.slot);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().state, RendererResourceLifecycleState::IMPORTED);
}

TEST(LibplaceboSourceFrameBuilderTest, StaticMetadataMapsButDynamicAndDolbyVisionAreNotAttached)
{
  ImportedSlot fixture;
  fixture.request.source.staticMetadata.contentLight = VideoContentLightMetadata{1000, 400};
  VideoMasteringDisplayMetadata mastering;
  mastering.luminance = VideoMasteringDisplayLuminance{
      VideoColorRational{1, 10000}, VideoColorRational{1000, 1}};
  fixture.request.source.staticMetadata.masteringDisplay = mastering;
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  CLibplaceboSourceFrameBuilder builder;
  auto result = builder.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  const auto& frame = result.prepared->Frames().front().Frame();
  EXPECT_FLOAT_EQ(frame.color.hdr.min_luma, 0.0001F);
  EXPECT_FLOAT_EQ(frame.color.hdr.max_luma, 1000.0F);
  EXPECT_EQ(frame.color.hdr.max_cll, 1000.0F);
  EXPECT_EQ(frame.color.hdr.max_fall, 400.0F);
  EXPECT_EQ(frame.repr.dovi, nullptr);
}

TEST(LibplaceboSourceFrameBuilderTest, DolbyVisionBackingRemainsAddressStableAcrossPreparedFrameMove)
{
  ImportedSlot fixture;
  ConfigureQualifiedNoNlqDolbyVision(fixture.request);
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  CLibplaceboSourceFrameBuilder builder;
  auto result = builder.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});
  ASSERT_TRUE(result.IsSuccess());
  const pl_dovi_metadata* const before = result.prepared->Frames().front().Frame().repr.dovi;
  ASSERT_NE(before, nullptr);
  auto moved = std::move(*result.prepared);
  ASSERT_EQ(moved.Frames().size(), 1U);
  EXPECT_EQ(moved.Frames().front().Frame().repr.dovi, before);
  EXPECT_FLOAT_EQ(moved.Frames().front().Frame().repr.dovi->comp[0].poly_coeffs[0][1], 1.0F);
}

TEST(LibplaceboSourceFrameBuilderTest, Profile5BuildsOneQualifiedSingleLayerDolbyVisionFrame)
{
  ImportedSlot fixture;
  ConfigureQualifiedNoNlqDolbyVision(fixture.request);
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  const auto result =
      CLibplaceboSourceFrameBuilder{}.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  ASSERT_EQ(result.prepared->Frames().size(), 1U);
  const auto& prepared = result.prepared->Frames().front();
  const auto& frame = prepared.Frame();
  EXPECT_EQ(prepared.Resource(), fixture.resources.primary);
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);
  ASSERT_NE(frame.repr.dovi, nullptr);
  EXPECT_FALSE(frame.repr.dovi->nlq_active);
  EXPECT_EQ(frame.enhancement_layer, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_2020);
}

TEST(LibplaceboSourceFrameBuilderTest, Profile5KeepsDecodedAndDolbyPrecisionDomainsDistinct)
{
  ImportedSlot fixture;
  ConfigureQualifiedNoNlqDolbyVision(fixture.request);
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  const auto result =
      CLibplaceboSourceFrameBuilder{}.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  const auto& source = fixture.request.source;
  EXPECT_EQ(source.layout.sampleDepth, 10);
  EXPECT_EQ(source.layout.storageDepth, 16);
  EXPECT_EQ(source.dolbyVisionSignal.signalBitDepth, 12);
  EXPECT_EQ(source.dolbyVisionReshape.outputBitDepth, 12);
  EXPECT_EQ(result.prepared->Frames().size(), 1U);
  EXPECT_EQ(result.prepared->Frames().front().Frame().repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);
  ASSERT_NE(result.prepared->Frames().front().Frame().repr.dovi, nullptr);
  EXPECT_EQ(result.prepared->Frames().front().Frame().enhancement_layer, nullptr);
  EXPECT_EQ(fixture.request.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
}

TEST(LibplaceboSourceFrameBuilderTest,
     Profile5QualifiedReshapeOverridesUnspecifiedContainerColor)
{
  ImportedSlot fixture;
  ConfigureQualifiedNoNlqDolbyVision(fixture.request);
  fixture.request.source.encoding = {AVCOL_PRI_UNSPECIFIED, AVCOL_TRC_UNSPECIFIED,
                                     AVCOL_SPC_UNSPECIFIED, VideoColorRange::UNKNOWN,
                                     AVCHROMA_LOC_UNSPECIFIED};
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  const auto result =
      CLibplaceboSourceFrameBuilder{}.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  ASSERT_EQ(result.prepared->Frames().size(), 1U);
  const auto& frame = result.prepared->Frames().front().Frame();
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);
  ASSERT_NE(frame.repr.dovi, nullptr);
  EXPECT_FALSE(frame.repr.dovi->nlq_active);
  EXPECT_EQ(frame.enhancement_layer, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_2020);
}

TEST(LibplaceboSourceFrameBuilderTest, Profile7MelBuildsQualifiedDolbyVisionDescription)
{
  ImportedSlot fixture;
  ConfigureQualifiedNoNlqDolbyVision(fixture.request);
  fixture.request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  fixture.request.source.dolbyVision = {7,
                                        9,
                                        0,
                                        true,
                                        true,
                                        DolbyVisionResidualRequirement::NONE,
                                        DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  auto& reshape = fixture.request.source.dolbyVisionReshape;
  reshape.residualDisabled = false;
  reshape.hasNlq = true;
  reshape.coefficientLog2Denominator = 23;
  reshape.horizontalPartitions = 1;
  reshape.verticalPartitions = 1;
  reshape.nlqPivots = {1, 2};
  for (auto& component : reshape.nlq)
    component = {0, UINT64_C(1) << 23, 0, 0};
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  const auto result =
      CLibplaceboSourceFrameBuilder{}.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  const auto& frame = result.prepared->Frames().front().Frame();
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);
  EXPECT_NE(frame.repr.dovi, nullptr);
  EXPECT_FALSE(frame.repr.dovi->nlq_active);
  EXPECT_EQ(frame.enhancement_layer, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
}

TEST(LibplaceboSourceFrameBuilderTest,
     Profile7FelBuildsAddressStablePrimaryAndEnhancementFrames)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  ImportedSlot fixture{AV_PIX_FMT_P010LE, true};
  ConfigureQualifiedProfile7Fel(fixture.request);
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());
  auto primary = fixture.Borrow();
  auto enhancement = fixture.BorrowEnhancement();
  ASSERT_TRUE(primary.IsAccepted());
  ASSERT_TRUE(enhancement.IsAccepted());
  QualifiedVideoExecutionContributors contributors;
  contributors.primary = {71, fixture.request.identity.timelineGeneration};
  contributors.enhancement = {{71, fixture.request.identity.timelineGeneration}, 5, 0.0, 0.0,
                              std::nullopt};
  const auto execution = QualifiedVideoExecution::Process(fixture.request, contributors);
  ASSERT_TRUE(execution.IsGenerationQualified());

  auto result = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*primary.borrow), nullptr, &execution, {}, std::move(*enhancement.borrow)});

  ASSERT_TRUE(result.IsSuccess());
  ASSERT_EQ(result.prepared->Frames().size(), 2U);
  const auto& primaryFrame = result.prepared->Frames()[0].Frame();
  const auto& enhancementFrame = result.prepared->Frames()[1].Frame();
  EXPECT_EQ(primaryFrame.repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);
  ASSERT_NE(primaryFrame.repr.dovi, nullptr);
  EXPECT_TRUE(primaryFrame.repr.dovi->nlq_active);
  EXPECT_EQ(primaryFrame.enhancement_layer, &enhancementFrame);
  EXPECT_EQ(enhancementFrame.crop.x1, 8.0F);
  EXPECT_EQ(enhancementFrame.crop.y1, 4.0F);
  EXPECT_EQ(enhancementFrame.repr.bits.color_depth, 10);
  EXPECT_EQ(enhancementFrame.acquire, nullptr);
  EXPECT_EQ(enhancementFrame.release, nullptr);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboSourceFrameBuilderTest, Profile7FelPreservesMappedEnhancementSynchronization)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  ImportedSlot fixture{AV_PIX_FMT_P010LE, true, LibplaceboFrameImporterKind::VULKAN_FRAME};
  ConfigureQualifiedProfile7Fel(fixture.request);
  auto primary = fixture.Borrow();
  auto enhancement = fixture.BorrowEnhancement();
  ASSERT_TRUE(primary.IsAccepted());
  ASSERT_TRUE(enhancement.IsAccepted());
  const auto* mapped = enhancement.borrow->Bundle().mappedFrame.get();
  ASSERT_NE(mapped, nullptr);
  ASSERT_NE(mapped->acquire, nullptr);
  ASSERT_NE(mapped->release, nullptr);
  ASSERT_NE(mapped->user_data, nullptr);
  QualifiedVideoExecutionContributors contributors;
  contributors.primary = {71, fixture.request.identity.timelineGeneration};
  contributors.enhancement = {{71, fixture.request.identity.timelineGeneration}, 5, 0.0, 0.0,
                              std::nullopt};
  const auto execution = QualifiedVideoExecution::Process(fixture.request, contributors);
  ASSERT_TRUE(execution.IsGenerationQualified());

  auto result = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*primary.borrow), nullptr, &execution, {}, std::move(*enhancement.borrow)});
  ASSERT_TRUE(result.IsSuccess());
  ASSERT_EQ(result.prepared->Frames().size(), 2U);
  const auto& el = result.prepared->Frames()[1].Frame();
  EXPECT_EQ(result.prepared->Frames()[0].Frame().enhancement_layer, &el);
  EXPECT_EQ(el.acquire, mapped->acquire);
  EXPECT_EQ(el.release, mapped->release);
  EXPECT_EQ(el.user_data, mapped->user_data);
  ASSERT_EQ(el.num_planes, mapped->num_planes);
  ASSERT_EQ(el.num_planes, 2);
  EXPECT_EQ(el.planes[0].texture, mapped->planes[0].texture);
  EXPECT_EQ(el.planes[1].texture, mapped->planes[1].texture);
  EXPECT_EQ(el.planes[1].flipped, mapped->planes[1].flipped);
  EXPECT_EQ(el.repr.bits.sample_depth, 16);
  EXPECT_EQ(el.repr.bits.color_depth, 10);
  EXPECT_EQ(el.repr.bits.bit_shift, 6);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboSourceFrameBuilderTest,
     Profile7BlOnlyDiagnosticSuppressesDoviAndEnhancementWithoutMutatingPolicy)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  ImportedSlot fixture{AV_PIX_FMT_P010LE, true};
  ConfigureQualifiedProfile7Fel(fixture.request);
  auto primary = fixture.Borrow();
  auto enhancement = fixture.BorrowEnhancement();
  ASSERT_TRUE(primary.IsAccepted());
  ASSERT_TRUE(enhancement.IsAccepted());
  const auto primaryResource = primary.borrow->Resource();
  QualifiedVideoExecutionContributors contributors;
  contributors.primary = {71, fixture.request.identity.timelineGeneration};
  contributors.enhancement = {{71, fixture.request.identity.timelineGeneration}, 5, 0.0, 0.0,
                              std::nullopt};
  const auto execution = QualifiedVideoExecution::Process(fixture.request, contributors);
  ASSERT_TRUE(execution.IsGenerationQualified());

  const auto result = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*primary.borrow), nullptr, &execution, {}, std::move(*enhancement.borrow), true});

  ASSERT_TRUE(result.IsSuccess());
  ASSERT_EQ(result.prepared->Frames().size(), 1U);
  const auto& frame = result.prepared->Frames().front().Frame();
  EXPECT_EQ(result.prepared->Frames().front().Resource(), primaryResource);
  EXPECT_EQ(frame.repr.dovi, nullptr);
  EXPECT_EQ(frame.enhancement_layer, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_2020);

  // The probe controls only this transient libplacebo frame. It cannot turn a
  // residual-qualified policy/execution into a fallback or alter identities.
  EXPECT_EQ(fixture.request.processing.dolbyVisionReshape, DolbyVisionReshapeMode::REQUIRED);
  EXPECT_EQ(fixture.request.source.dolbyVision->residualRequirement,
            DolbyVisionResidualRequirement::REQUIRED);
  ASSERT_NE(execution.Identity(), nullptr);
  ASSERT_NE(execution.Handle(), nullptr);
  EXPECT_EQ(execution.Identity()->epoch, fixture.request.identity.epoch);
  EXPECT_EQ(execution.Identity()->sequence, fixture.request.identity.sequence);
  EXPECT_EQ(execution.Identity()->timelineGeneration, fixture.request.identity.timelineGeneration);
  EXPECT_EQ(*execution.Handle(), fixture.request.handle);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboSourceFrameBuilderTest, Profile7BlOnlyDiagnosticDisabledLeavesFelUnchanged)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  ImportedSlot fixture{AV_PIX_FMT_P010LE, true};
  ConfigureQualifiedProfile7Fel(fixture.request);
  auto primary = fixture.Borrow();
  auto enhancement = fixture.BorrowEnhancement();
  ASSERT_TRUE(primary.IsAccepted());
  ASSERT_TRUE(enhancement.IsAccepted());
  QualifiedVideoExecutionContributors contributors;
  contributors.primary = {71, fixture.request.identity.timelineGeneration};
  contributors.enhancement = {{71, fixture.request.identity.timelineGeneration}, 5, 0.0, 0.0,
                              std::nullopt};
  const auto execution = QualifiedVideoExecution::Process(fixture.request, contributors);

  const auto result = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*primary.borrow), nullptr, &execution, {}, std::move(*enhancement.borrow), false});

  ASSERT_TRUE(result.IsSuccess());
  ASSERT_EQ(result.prepared->Frames().size(), 2U);
  EXPECT_NE(result.prepared->Frames().front().Frame().repr.dovi, nullptr);
  EXPECT_NE(result.prepared->Frames().front().Frame().enhancement_layer, nullptr);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboSourceFrameBuilderTest, Profile7FelWithIncompleteNlqFailsBeforeFrameAttachment)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  ImportedSlot fixture{AV_PIX_FMT_P010LE, true};
  ConfigureQualifiedProfile7Fel(fixture.request);
  fixture.request.source.dolbyVisionReshape.hasNlq = false;
  EXPECT_FALSE(fixture.request.source.IsStructurallyValid());
  auto primary = fixture.Borrow();
  auto enhancement = fixture.BorrowEnhancement();
  ASSERT_TRUE(primary.IsAccepted());
  ASSERT_TRUE(enhancement.IsAccepted());
  QualifiedVideoExecutionContributors contributors;
  contributors.primary = {71, fixture.request.identity.timelineGeneration};
  contributors.enhancement = {{71, fixture.request.identity.timelineGeneration}, 5, 0.0, 0.0,
                              std::nullopt};
  const auto execution = QualifiedVideoExecution::Process(fixture.request, contributors);
  ASSERT_TRUE(execution.IsGenerationQualified());

  const auto result = CLibplaceboSourceFrameBuilder{}.BuildPrimary(
      {std::move(*primary.borrow), nullptr, &execution, {}, std::move(*enhancement.borrow)});

  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR);
  EXPECT_FALSE(result.prepared.has_value());
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboSourceFrameBuilderTest, HlgSourceTransferRemainsHlgAndPreparedFrameOwnsNoTexture)
{
  ImportedSlot fixture;
  fixture.request.source.classification = VideoSourceClassification::HLG;
  fixture.request.source.encoding.transfer = AVCOL_TRC_ARIB_STD_B67;
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  {
    CLibplaceboSourceFrameBuilder builder;
    auto result = builder.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});
    ASSERT_TRUE(result.IsSuccess());
    EXPECT_EQ(result.prepared->Frames().front().Frame().color.transfer, PL_COLOR_TRC_HLG);
  }

  const auto snapshot = fixture.slots.Snapshot(fixture.slot);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->resourceStates.front().activeBorrows, 0U);
  EXPECT_EQ(snapshot->resourceStates.front().state, RendererResourceLifecycleState::IMPORTED);
  EXPECT_EQ(fixture.importer.retireCalls, 0);
  EXPECT_TRUE(snapshot->resourceStates.front().outstandingWork.empty());
}

TEST(LibplaceboSourceFrameBuilderTest, UnspecifiedDolbyVisionTransferIsNotReinterpretedAsSdr)
{
  ImportedSlot fixture;
  fixture.request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  fixture.request.source.encoding.transfer = AVCOL_TRC_UNSPECIFIED;
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  CLibplaceboSourceFrameBuilder builder;
  const auto result = builder.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR);
}

TEST(LibplaceboSourceFrameBuilderTest,
     AuthorizedProfile7CompatibleBaseFallbackDescribesPqWithoutDolbyVision)
{
  ImportedSlot fixture;
  const auto authorization = MakeCompatibleDolbyVisionBaseLayerFallback(fixture.request);
  ASSERT_TRUE(authorization.IsGenerationQualified());
  ASSERT_TRUE(authorization.source.IsStructurallyValid());

  const auto result = BuildDirect(fixture, authorization);

  ASSERT_TRUE(result.IsSuccess());
  ASSERT_TRUE(result.prepared.has_value());
  const auto& frame = result.prepared->Frames().front().Frame();
  EXPECT_EQ(authorization.source.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_7);
  EXPECT_EQ(frame.repr.dovi, nullptr);
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_BT_2020_NC);
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_2020);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_EQ(frame.color.hdr.max_cll, 1000.0F);
  EXPECT_EQ(frame.color.hdr.max_fall, 400.0F);
}

TEST(LibplaceboSourceFrameBuilderTest, UnprovenProfile7BaseFallbackFailsClosed)
{
  ImportedSlot fixture;
  auto authorization = MakeCompatibleDolbyVisionBaseLayerFallback(fixture.request);
  authorization.source.dolbyVision->baseLayerCompatibility =
      DolbyVisionBaseLayerCompatibility::UNPROVEN;
  ASSERT_TRUE(authorization.IsGenerationQualified());

  const auto result = BuildDirect(fixture, authorization);

  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR);
  EXPECT_FALSE(result.prepared.has_value());
}

TEST(LibplaceboSourceFrameBuilderTest, SemanticallyInconsistentProfile7DirectAuthorizationFailsClosed)
{
  ImportedSlot fixture;
  auto authorization = MakeCompatibleDolbyVisionBaseLayerFallback(fixture.request);
  authorization.disposition = PolicyDisposition::SUPPORTED;
  authorization.execution = ColorExecutionDisposition::DIRECT;
  authorization.safeFallbackExecution = SafeFallbackExecution::NONE;
  ASSERT_TRUE(authorization.IsGenerationQualified());

  const auto result = BuildDirect(fixture, authorization);

  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR);
  EXPECT_FALSE(result.prepared.has_value());
}

TEST(LibplaceboSourceFrameBuilderTest, Profile5CannotUseCompatibleBaseFallbackRoute)
{
  ImportedSlot fixture;
  auto authorization = MakeCompatibleDolbyVisionBaseLayerFallback(fixture.request);
  authorization.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  authorization.source.dolbyVision = {5,
                                      9,
                                      1,
                                      true,
                                      false,
                                      DolbyVisionResidualRequirement::NONE,
                                      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  ASSERT_TRUE(authorization.IsGenerationQualified());

  const auto result = BuildDirect(fixture, authorization);

  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR);
  EXPECT_FALSE(result.prepared.has_value());
}

TEST(LibplaceboSourceFrameBuilderTest, Profile81CompatibleBaseFallbackRemainsAvailable)
{
  ImportedSlot fixture;
  auto authorization = MakeCompatibleDolbyVisionBaseLayerFallback(fixture.request);
  authorization.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  authorization.source.dolbyVision = {8,
                                      9,
                                      1,
                                      true,
                                      false,
                                      DolbyVisionResidualRequirement::NONE,
                                      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  authorization.source.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {0x01, 0x02, 0x03}};
  authorization.processing.path = ProcessingPath::DIRECT;
  authorization.processing.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_SKIP;
  authorization.processing.dynamicMetadata = DynamicMetadataMode::NONE;
  authorization.reason = PolicyReason::DV_OPTIONAL_RESHAPE_SKIPPED;
  ASSERT_TRUE(authorization.IsGenerationQualified());

  const auto result = BuildDirect(fixture, authorization);

  ASSERT_TRUE(result.IsSuccess());
  const auto& prepared = result.prepared->Frames().front();
  const auto& frame = prepared.Frame();
  EXPECT_EQ(authorization.source.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_8_1);
  EXPECT_EQ(authorization.source.dynamicMetadata.dolbyVisionRpu.payload,
            (std::vector<uint8_t>{0x01, 0x02, 0x03}));
  EXPECT_EQ(authorization.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(frame.repr.dovi, nullptr);
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_BT_2020_NC);
  EXPECT_EQ(frame.repr.levels, PL_COLOR_LEVELS_LIMITED);
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_2020);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
  EXPECT_FLOAT_EQ(frame.color.hdr.max_cll, 1000.0F);
  EXPECT_FLOAT_EQ(frame.color.hdr.max_fall, 400.0F);
}

TEST(LibplaceboSourceFrameBuilderTest,
     Profile81DirectLayoutRejectionNamesTheExactDecodedExtentPredicate)
{
  ImportedSlot fixture;
  auto authorization = MakeCompatibleDolbyVisionBaseLayerFallback(fixture.request);
  authorization.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  authorization.source.dolbyVision = {8, 9, 1, true, false,
                                      DolbyVisionResidualRequirement::NONE,
                                      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  authorization.processing.path = ProcessingPath::DIRECT;
  authorization.processing.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_SKIP;
  authorization.processing.dynamicMetadata = DynamicMetadataMode::NONE;
  authorization.source.layout.decodedHeight = 10;
  authorization.source.layout.codedHeight = 10;
  authorization.source.layout.visibleHeight = 10;
  ASSERT_TRUE(authorization.IsGenerationQualified());

  const auto result = BuildDirect(fixture, authorization);

  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR);
  EXPECT_FALSE(result.prepared.has_value());
  ASSERT_NE(result.rejectionPredicate, nullptr);
  EXPECT_STREQ(result.rejectionPredicate, "SOURCE_DECODED_HEIGHT_MISMATCH");
}

TEST(LibplaceboSourceFrameBuilderTest,
     ImportedResourceQualificationNamesTheExactStructuralPredicate)
{
  LibplaceboImportedResourceLayout imported;
  const char* rejectionPredicate{};

  const auto qualified = ToQualifiedImportedLayout(imported, &rejectionPredicate);

  EXPECT_FALSE(qualified.has_value());
  ASSERT_NE(rejectionPredicate, nullptr);
  EXPECT_STREQ(rejectionPredicate, "IMPORTED_LAYOUT_NOT_STRUCTURALLY_VALID");
}

TEST(LibplaceboSourceFrameBuilderTest,
     Profile81BaseFallbackRejectsRpuProcessingAuthorization)
{
  ImportedSlot fixture;
  auto authorization = MakeCompatibleDolbyVisionBaseLayerFallback(fixture.request);
  authorization.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  authorization.source.dolbyVision = {8, 9, 1, true, false,
                                      DolbyVisionResidualRequirement::NONE,
                                      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  authorization.processing.path = ProcessingPath::COLOR_PROCESSOR;
  authorization.processing.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_APPLY;
  authorization.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  ASSERT_TRUE(authorization.IsGenerationQualified());

  const auto result = BuildDirect(fixture, authorization);

  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR);
  EXPECT_FALSE(result.prepared.has_value());
}

TEST(LibplaceboSourceFrameBuilderTest,
     Profile84CompatibleHlgFallbackDoesNotAttachDolbyVision)
{
  ImportedSlot fixture;
  ConfigureQualifiedProfile84HlgFallback(fixture.request);
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());
  ASSERT_TRUE(ValidateVideoColorRenderRequest(fixture.request, fixture.request.handle,
                                              fixture.request.identity));
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  const auto result =
      CLibplaceboSourceFrameBuilder{}.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  const auto& frame = result.prepared->Frames().front().Frame();
  EXPECT_EQ(fixture.request.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(fixture.request.processing.dolbyVisionReshape, DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(frame.repr.dovi, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_HLG);
}

TEST(LibplaceboSourceFrameBuilderTest,
     UnsupportedDolbyVisionCompatibleBaseFallbackDoesNotAttachDolbyVision)
{
  ImportedSlot fixture;
  auto authorization = MakeCompatibleDolbyVisionBaseLayerFallback(fixture.request);
  authorization.source.classification = VideoSourceClassification::DOLBY_VISION_UNSUPPORTED;
  authorization.source.dolbyVision = {10,
                                      9,
                                      1,
                                      true,
                                      false,
                                      DolbyVisionResidualRequirement::NONE,
                                      DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  ASSERT_TRUE(authorization.IsGenerationQualified());

  const auto result = BuildDirect(fixture, authorization);

  ASSERT_TRUE(result.IsSuccess());
  const auto& frame = result.prepared->Frames().front().Frame();
  EXPECT_EQ(authorization.disposition, PolicyDisposition::SAFE_FALLBACK);
  EXPECT_EQ(frame.repr.dovi, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
}


// FS2-C RGB source representation authority

TEST(LibplaceboSourceFrameBuilderTest,
     RgbPixelOrganizationOverridesYuvMatrixWithoutErasingSourceColorFacts)
{
  ImportedSlot fixture;
  auto request = fixture.request;

  const auto structure =
      KODI::VIDEO::DescribeVideoSourcePixelStructure(
          AV_PIX_FMT_GBRP10LE);

  ASSERT_TRUE(structure.has_value());
  ASSERT_TRUE(structure->IsStructurallyValid());
  ASSERT_EQ(
      structure->organization,
      KODI::VIDEO::VideoSourcePixelOrganization::RGB);

  // Deliberately leave a BT.709 matrix fact in the source encoding.
  // This is the failure mode FS2-C is closing: decoded RGB samples must
  // not be interpreted through a YCbCr matrix simply because that
  // metadata remains present.
  request.source.classification =
      VideoSourceClassification::SDR;
  request.source.encoding.primaries = AVCOL_PRI_BT709;
  request.source.encoding.transfer = AVCOL_TRC_BT709;
  request.source.encoding.matrix = AVCOL_SPC_BT709;
  request.source.encoding.range = VideoColorRange::LIMITED;
  request.source.encoding.chromaLocation = AVCHROMA_LOC_LEFT;

  request.source.layout.pixelFormat = AV_PIX_FMT_GBRP10LE;
  request.source.layout.planeCount = 3;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {
      10, 16, 0, VideoSamplePacking::LSB_ALIGNED};
  request.source.layout.pixelStructure = *structure;

  // Qualified presentation topology: three full-resolution single
  // component RGB planes.
  request.importedLayout = {};
  request.importedLayout.importedTextureCount = 3;
  request.importedLayout.libplaceboPlaneCount = 3;
  request.importedLayout.planes[0] = {1, 0, 0};
  request.importedLayout.planes[1] = {1, 0, 0};
  request.importedLayout.planes[2] = {1, 0, 0};
  request.importedLayout.packing =
      request.source.layout.packing;

  ASSERT_TRUE(request.source.IsStructurallyValid());
  ASSERT_TRUE(request.importedLayout.IsStructurallyValid());

  LibplaceboImportedResourceLayout imported;
  imported.sourceLayoutKind =
      VideoSourceLayoutKind::SOFTWARE_PLANES;
  imported.decodedWidth =
      request.source.layout.decodedWidth;
  imported.decodedHeight =
      request.source.layout.decodedHeight;
  imported.sampleDepth = 10;
  imported.storageDepth = 16;
  imported.bitShift = 0;

  imported.planes = {
      {0,
       request.source.layout.decodedWidth,
       request.source.layout.decodedHeight,
       1,
       {PL_CHANNEL_G,
        PL_CHANNEL_NONE,
        PL_CHANNEL_NONE,
        PL_CHANNEL_NONE}},
      {1,
       request.source.layout.decodedWidth,
       request.source.layout.decodedHeight,
       1,
       {PL_CHANNEL_B,
        PL_CHANNEL_NONE,
        PL_CHANNEL_NONE,
        PL_CHANNEL_NONE}},
      {2,
       request.source.layout.decodedWidth,
       request.source.layout.decodedHeight,
       1,
       {PL_CHANNEL_R,
        PL_CHANNEL_NONE,
        PL_CHANNEL_NONE,
        PL_CHANNEL_NONE}},
  };

  ASSERT_TRUE(imported.IsStructurallyValid());

  pl_frame frame{};
  frame.num_planes = 3;

  frame.planes[0].components = 1;
  frame.planes[0].component_mapping[0] = PL_CHANNEL_G;

  frame.planes[1].components = 1;
  frame.planes[1].component_mapping[0] = PL_CHANNEL_B;

  frame.planes[2].components = 1;
  frame.planes[2].component_mapping[0] = PL_CHANNEL_R;

  const auto status =
      PopulateLibplaceboSourceFrameDescription(
          request, imported, frame);

  ASSERT_EQ(
      status,
      LibplaceboSourceFrameDescriptionStatus::SUCCESS);

  // Pixel organization determines sample representation.
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_RGB);

  // RGB does not imply full-range. Preserve the actual source fact.
  EXPECT_EQ(frame.repr.levels, PL_COLOR_LEVELS_LIMITED);

  EXPECT_EQ(frame.repr.bits.sample_depth, 16);
  EXPECT_EQ(frame.repr.bits.color_depth, 10);
  EXPECT_EQ(frame.repr.bits.bit_shift, 0);

  // Primaries and transfer remain independent color facts.
  EXPECT_EQ(frame.color.primaries, PL_COLOR_PRIM_BT_709);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_BT_1886);

  // Physical plane ordering and logical component mappings are not
  // rewritten by source-description policy.
  EXPECT_EQ(frame.planes[0].component_mapping[0],
            PL_CHANNEL_G);
  EXPECT_EQ(frame.planes[1].component_mapping[0],
            PL_CHANNEL_B);
  EXPECT_EQ(frame.planes[2].component_mapping[0],
            PL_CHANNEL_R);

  EXPECT_FLOAT_EQ(frame.planes[0].shift_x, 0.0F);
  EXPECT_FLOAT_EQ(frame.planes[0].shift_y, 0.0F);
  EXPECT_FLOAT_EQ(frame.planes[1].shift_x, 0.0F);
  EXPECT_FLOAT_EQ(frame.planes[1].shift_y, 0.0F);
  EXPECT_FLOAT_EQ(frame.planes[2].shift_x, 0.0F);
  EXPECT_FLOAT_EQ(frame.planes[2].shift_y, 0.0F);
}

TEST(LibplaceboSourceFrameBuilderTest,
     HardwareP010DescriptionPreservesMsbAlignedTenInSixteenRepresentation)
{
  auto request = MakeRequest(AV_PIX_FMT_P010LE);
  request.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  request.source.layout.pixelStructure = *DescribeVideoSourcePixelStructure(AV_PIX_FMT_P010LE);
  ASSERT_TRUE(request.source.IsStructurallyValid());
  const auto decoded = DescribeDecodedImage(request.source.layout);
  ASSERT_TRUE(decoded.has_value());
  const auto imported = DescribeLibplaceboImportedResourceLayout(*decoded);
  ASSERT_TRUE(imported.has_value());
  ASSERT_EQ(imported->planes.size(), 2U);

  pl_frame frame{};
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(request, *imported, frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(frame.repr.bits.sample_depth, 16);
  EXPECT_EQ(frame.repr.bits.color_depth, 10);
  EXPECT_EQ(frame.repr.bits.bit_shift, 6);
  const auto importedDescription = DescribeLibplaceboImportedResourceLayout(*decoded);
  ASSERT_TRUE(importedDescription);
  ASSERT_EQ(importedDescription->planes.size(), 2U);
  EXPECT_EQ(importedDescription->planes[0].componentCount, 1);
  EXPECT_EQ(importedDescription->planes[0].componentMapping[0], PL_CHANNEL_Y);
  EXPECT_EQ(importedDescription->planes[1].componentCount, 2);
  EXPECT_EQ(importedDescription->planes[1].componentMapping[0], PL_CHANNEL_CB);
  EXPECT_EQ(importedDescription->planes[1].componentMapping[1], PL_CHANNEL_CR);
}

TEST(LibplaceboSourceFrameBuilderTest,
     HardwareNv12DescriptionRequiresExactLumaAndInterleavedChromaMapping)
{
  auto request = MakeRequest(AV_PIX_FMT_NV12);
  request.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  request.source.layout.pixelStructure = *DescribeVideoSourcePixelStructure(AV_PIX_FMT_NV12);
  ASSERT_TRUE(request.source.IsStructurallyValid());
  const auto decoded = DescribeDecodedImage(request.source.layout);
  ASSERT_TRUE(decoded.has_value());
  const auto imported = DescribeLibplaceboImportedResourceLayout(*decoded);
  ASSERT_TRUE(imported.has_value());
  ASSERT_EQ(imported->planes.size(), 2U);
  EXPECT_EQ(imported->planes[0].componentMapping[0], PL_CHANNEL_Y);
  EXPECT_EQ(imported->planes[1].componentMapping[0], PL_CHANNEL_CB);
  EXPECT_EQ(imported->planes[1].componentMapping[1], PL_CHANNEL_CR);

  pl_frame frame{};
  ASSERT_EQ(PopulateLibplaceboSourceFrameDescription(request, *imported, frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_BT_709);
  EXPECT_EQ(frame.repr.levels, PL_COLOR_LEVELS_LIMITED);
  EXPECT_EQ(frame.repr.bits.sample_depth, 8);
  EXPECT_EQ(frame.repr.bits.color_depth, 8);
  EXPECT_EQ(frame.repr.bits.bit_shift, 0);
  // The source-description function qualifies representation metadata and
  // crop only. Physical plane bindings are installed by the importer/builder.
  EXPECT_EQ(imported->planes[0].componentCount, 1);
  EXPECT_EQ(imported->planes[0].componentMapping[0], PL_CHANNEL_Y);
  EXPECT_EQ(imported->planes[1].componentCount, 2);
  EXPECT_EQ(imported->planes[1].componentMapping[0], PL_CHANNEL_CB);
  EXPECT_EQ(imported->planes[1].componentMapping[1], PL_CHANNEL_CR);

  auto wrongMapping = *imported;
  wrongMapping.planes[1].componentMapping[0] = PL_CHANNEL_CR;
  wrongMapping.planes[1].componentMapping[1] = PL_CHANNEL_CB;
  const char* predicate{};
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(request, wrongMapping, frame, &predicate),
            LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);
  ASSERT_NE(predicate, nullptr);
  EXPECT_STREQ(predicate, "SOURCE_IMPORTED_COMPONENT_MAPPING_MISMATCH");

  auto undersizedChroma = *imported;
  undersizedChroma.planes[1].width = 7;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(request, undersizedChroma, frame),
            LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);

  auto wrongChromaPlaneCount = *imported;
  wrongChromaPlaneCount.planes[1].componentCount = 1;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(request, wrongChromaPlaneCount, frame),
            LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);
}

TEST(LibplaceboSourceFrameBuilderTest,
     HardwareP010CodedPaddingPreservesVisibleCropAndRejectsUndersizedStorage)
{
  auto request = MakeRequest(AV_PIX_FMT_P010LE);
  request.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  request.source.layout.pixelStructure = *DescribeVideoSourcePixelStructure(AV_PIX_FMT_P010LE);
  request.source.layout.codedHeight = 16; // Decoded/visible height remains eight.
  ASSERT_TRUE(request.source.IsStructurallyValid());
  const auto decoded = DescribeDecodedImage(request.source.layout);
  ASSERT_TRUE(decoded.has_value());
  auto imported = DescribeLibplaceboImportedResourceLayout(*decoded);
  ASSERT_TRUE(imported.has_value());
  ASSERT_EQ(imported->planes.size(), 2U);

  // Physical mapped Vulkan allocation is 16 high, with a 4:2:0 chroma plane.
  imported->decodedHeight = 16;
  imported->planes[0].height = 16;
  imported->planes[1].height = 8;
  ASSERT_TRUE(imported->IsStructurallyValid());

  pl_frame frame{};
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(request, *imported, frame),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_FLOAT_EQ(frame.crop.x0, 1.0F);
  EXPECT_FLOAT_EQ(frame.crop.x1, 15.0F);
  EXPECT_FLOAT_EQ(frame.crop.y0, 0.0F);
  EXPECT_FLOAT_EQ(frame.crop.y1, 8.0F); // Never expose the coded padding.

  auto undersized = *imported;
  undersized.decodedHeight = 12; // Below the documented coded allocation.
  undersized.planes[0].height = 12;
  undersized.planes[1].height = 6;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(request, undersized, frame),
            LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);

  auto software = request;
  software.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  auto softwareImported = *imported;
  softwareImported.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(software, softwareImported, frame),
            LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);
}

TEST(LibplaceboSourceFrameBuilderTest,
     HardwareP010VisibleVersusAllocationGeometryIsSharedByProcessedAndDirectPaths)
{
  auto request = MakeRequest(AV_PIX_FMT_P010LE);
  request.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  request.source.layout.pixelStructure = *DescribeVideoSourcePixelStructure(AV_PIX_FMT_P010LE);
  request.source.layout.decodedWidth = 3840;
  request.source.layout.decodedHeight = 2014;
  request.source.layout.codedWidth = 3840;
  request.source.layout.codedHeight = 2016;
  request.source.layout.cropLeft = 0;
  request.source.layout.cropTop = 0;
  request.source.layout.cropRight = 0;
  request.source.layout.cropBottom = 0;
  request.source.layout.visibleWidth = 3840;
  request.source.layout.visibleHeight = 2014;
  request.visibleCrop = {};
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  ASSERT_TRUE(request.source.IsStructurallyValid());

  LibplaceboImportedResourceLayout imported;
  imported.sourceLayoutKind = VideoSourceLayoutKind::HARDWARE_PLANES;
  imported.decodedWidth = 3840;
  imported.decodedHeight = 2016;
  imported.sampleDepth = 10;
  imported.storageDepth = 16;
  imported.bitShift = 6;
  imported.planes = {{0, 3840, 2016, 1, {PL_CHANNEL_Y}},
                     {1, 1920, 1008, 2, {PL_CHANNEL_CB, PL_CHANNEL_CR}}};
  ASSERT_TRUE(imported.IsStructurallyValid());

  pl_frame processed{};
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(request, imported, processed),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_FLOAT_EQ(processed.crop.x0, 0.0F);
  EXPECT_FLOAT_EQ(processed.crop.y0, 0.0F);
  EXPECT_FLOAT_EQ(processed.crop.x1, 3840.0F);
  EXPECT_FLOAT_EQ(processed.crop.y1, 2014.0F);

  DirectVideoExecutionAuthorization direct;
  direct.identity = request.identity;
  direct.handle = request.handle;
  direct.source = request.source;
  direct.desiredOutput = request.desiredOutput;
  direct.disposition = PolicyDisposition::SUPPORTED;
  direct.execution = ColorExecutionDisposition::DIRECT;
  direct.rendererGeneration = request.rendererGeneration;
  direct.rendererExecutionGeneration = request.rendererExecutionGeneration;
  direct.displayGeneration = request.displayGeneration;
  direct.settingsGeneration = request.settingsGeneration;
  direct.visibleCrop = request.visibleCrop;
  ASSERT_TRUE(direct.IsGenerationQualified());

  pl_frame directFrame{};
  const char* rejection{};
  EXPECT_EQ(
      PopulateLibplaceboDirectSourceFrameDescription(direct, imported, directFrame, &rejection),
      LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(rejection, nullptr);
  EXPECT_FLOAT_EQ(directFrame.crop.y1, 2014.0F);

  auto compatibleBase = direct;
  compatibleBase.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  compatibleBase.source.dolbyVision = {8,
                                       9,
                                       1,
                                       true,
                                       false,
                                       DolbyVisionResidualRequirement::NONE,
                                       DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  compatibleBase.disposition = PolicyDisposition::SAFE_FALLBACK;
  compatibleBase.execution = ColorExecutionDisposition::SAFE_FALLBACK;
  compatibleBase.safeFallbackExecution = SafeFallbackExecution::DIRECT_PRESENTATION;
  compatibleBase.reason = PolicyReason::DV_BASE_LAYER_FALLBACK;
  compatibleBase.processing.path = ProcessingPath::DIRECT;
  compatibleBase.processing.dolbyVisionReshape = DolbyVisionReshapeMode::OPTIONAL_SKIP;
  pl_frame compatibleBaseFrame{};
  EXPECT_EQ(PopulateLibplaceboDirectSourceFrameDescription(compatibleBase, imported,
                                                           compatibleBaseFrame, &rejection),
            LibplaceboSourceFrameDescriptionStatus::SUCCESS);
  EXPECT_EQ(compatibleBaseFrame.repr.dovi, nullptr);
  EXPECT_FLOAT_EQ(compatibleBaseFrame.crop.y1, 2014.0F);

  auto undersized = imported;
  undersized.decodedHeight = 2015;
  undersized.planes[0].height = 2015;
  undersized.planes[1].height = 1008;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(request, undersized, processed, &rejection),
            LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);
  EXPECT_STREQ(rejection, "HARDWARE_ALLOCATION_BELOW_CODED_EXTENT");

  auto malformedChroma = imported;
  malformedChroma.planes[1].height = 1007;
  EXPECT_EQ(
      PopulateLibplaceboSourceFrameDescription(request, malformedChroma, processed, &rejection),
      LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);
  EXPECT_STREQ(rejection, "IMPORTED_PLANE_EXTENT_NOT_COVERED_BY_DECODED_EXTENT");

  auto malformedChromaOrder = imported;
  malformedChromaOrder.planes[1].componentMapping[0] = PL_CHANNEL_CR;
  malformedChromaOrder.planes[1].componentMapping[1] = PL_CHANNEL_CB;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(request, malformedChromaOrder, processed,
                                                     &rejection),
            LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);
  EXPECT_STREQ(rejection, "SOURCE_IMPORTED_COMPONENT_MAPPING_MISMATCH");

  auto invalidCrop = request;
  invalidCrop.visibleCrop.top = 1;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(invalidCrop, imported, processed, &rejection),
            LibplaceboSourceFrameDescriptionStatus::INVALID_CROP);
  EXPECT_STREQ(rejection, "VISIBLE_CROP_SOURCE_LAYOUT_MISMATCH");

  auto packingMismatch = imported;
  packingMismatch.bitShift = 5;
  EXPECT_EQ(
      PopulateLibplaceboSourceFrameDescription(request, packingMismatch, processed, &rejection),
      LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);
  EXPECT_STREQ(rejection, "SOURCE_BIT_SHIFT_MISMATCH");

  auto malformedSourceChroma = request;
  malformedSourceChroma.source.layout.pixelStructure.planes[1].heightShift = 0;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(malformedSourceChroma, imported, processed,
                                                     &rejection),
            LibplaceboSourceFrameDescriptionStatus::INVALID_SOURCE_COLOR);
  EXPECT_STREQ(rejection, "SOURCE_COLOR_STATE_NOT_STRUCTURALLY_VALID");

  auto softwareSource = request;
  softwareSource.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  softwareSource.source.layout.codedHeight = 2014;
  auto softwareImport = imported;
  softwareImport.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  EXPECT_EQ(PopulateLibplaceboSourceFrameDescription(softwareSource, softwareImport, processed,
                                                     &rejection),
            LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT);
  EXPECT_STREQ(rejection, "SOFTWARE_ALLOCATION_MUST_MATCH_DECODED_EXTENT");
}

TEST(LibplaceboSourceFrameBuilderTest, SoftwareUploadOfCodedPaddedPictureUsesDecodedExtent)
{
  // A software H.264 1080 picture is 1088 coded rows; the software importer uploads exactly the
  // 1080 decoded rows. The coded padding is not part of a software allocation.
  ImportedSlot fixture;
  auto request = fixture.request;
  const auto structure = KODI::VIDEO::DescribeVideoSourcePixelStructure(AV_PIX_FMT_GBRP10LE);
  ASSERT_TRUE(structure.has_value());
  request.source.classification = VideoSourceClassification::SDR;
  request.source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source.layout.kind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  request.source.layout.pixelFormat = AV_PIX_FMT_GBRP10LE;
  request.source.layout.planeCount = 3;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {10, 16, 0, VideoSamplePacking::LSB_ALIGNED};
  request.source.layout.pixelStructure = *structure;
  request.source.layout.codedHeight = request.source.layout.decodedHeight + 8;
  request.importedLayout = {};
  request.importedLayout.importedTextureCount = 3;
  request.importedLayout.libplaceboPlaneCount = 3;
  request.importedLayout.planes[0] = {1, 0, 0};
  request.importedLayout.planes[1] = {1, 0, 0};
  request.importedLayout.planes[2] = {1, 0, 0};
  request.importedLayout.packing = request.source.layout.packing;
  ASSERT_TRUE(request.source.IsStructurallyValid());
  ASSERT_TRUE(request.importedLayout.IsStructurallyValid());

  LibplaceboImportedResourceLayout imported;
  imported.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  imported.decodedWidth = request.source.layout.decodedWidth;
  imported.decodedHeight = request.source.layout.decodedHeight;
  imported.sampleDepth = 10;
  imported.storageDepth = 16;
  imported.bitShift = 0;
  const auto width = request.source.layout.decodedWidth;
  const auto height = request.source.layout.decodedHeight;
  imported.planes = {
      {0, width, height, 1, {PL_CHANNEL_G, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}},
      {1, width, height, 1, {PL_CHANNEL_B, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}},
      {2, width, height, 1, {PL_CHANNEL_R, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}},
  };
  ASSERT_TRUE(imported.IsStructurallyValid());

  const auto describe = [&](const LibplaceboImportedResourceLayout& layout, const char** rejection)
  {
    pl_frame frame{};
    frame.num_planes = 3;
    frame.planes[0].components = 1;
    frame.planes[0].component_mapping[0] = PL_CHANNEL_G;
    frame.planes[1].components = 1;
    frame.planes[1].component_mapping[0] = PL_CHANNEL_B;
    frame.planes[2].components = 1;
    frame.planes[2].component_mapping[0] = PL_CHANNEL_R;
    return PopulateLibplaceboSourceFrameDescription(request, layout, frame, rejection);
  };

  const char* rejection = nullptr;
  EXPECT_EQ(describe(imported, &rejection), LibplaceboSourceFrameDescriptionStatus::SUCCESS)
      << (rejection ? rejection : "");

  // The decoded extent itself is still enforced for every plane.
  auto shortPlane = imported;
  shortPlane.planes[2].height = height - 1;
  EXPECT_NE(describe(shortPlane, &rejection), LibplaceboSourceFrameDescriptionStatus::SUCCESS);
}

TEST(LibplaceboSourceFrameBuilderTest, DirectBuilderKeepsVisibleCropForQualifiedPaddedHardwareP010)
{
  ImportedSlot fixture{AV_PIX_FMT_P010LE, false, LibplaceboFrameImporterKind::VULKAN_FRAME, 3840,
                       2016};
  fixture.request.source.layout.decodedHeight = 2014;
  fixture.request.source.layout.codedHeight = 2016;
  fixture.request.source.layout.visibleHeight = 2014;
  fixture.request.source.layout.cropLeft = 0;
  fixture.request.source.layout.cropRight = 0;
  fixture.request.source.layout.visibleWidth = 3840;
  fixture.request.visibleCrop = {};
  fixture.request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  fixture.request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  fixture.request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  fixture.request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  fixture.request.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());

  DirectVideoExecutionAuthorization authorization;
  authorization.identity = fixture.request.identity;
  authorization.handle = fixture.request.handle;
  authorization.source = fixture.request.source;
  authorization.desiredOutput = fixture.request.desiredOutput;
  authorization.disposition = PolicyDisposition::SUPPORTED;
  authorization.execution = ColorExecutionDisposition::DIRECT;
  authorization.rendererGeneration = fixture.request.rendererGeneration;
  authorization.rendererExecutionGeneration = fixture.request.rendererExecutionGeneration;
  authorization.displayGeneration = fixture.request.displayGeneration;
  authorization.settingsGeneration = fixture.request.settingsGeneration;
  authorization.visibleCrop = fixture.request.visibleCrop;

  const auto result = BuildDirect(fixture, authorization);
  ASSERT_TRUE(result.IsSuccess()) << result.rejectionPredicate;
  EXPECT_FLOAT_EQ(result.prepared->Frames().front().Frame().crop.y1, 2014.0F);
}

TEST(LibplaceboSourceFrameBuilderTest, DirectBuilderPreservesTheExactUndersizedAllocationPredicate)
{
  ImportedSlot fixture{AV_PIX_FMT_P010LE, false, LibplaceboFrameImporterKind::VULKAN_FRAME, 3840,
                       2015};
  fixture.request.source.layout.decodedHeight = 2014;
  fixture.request.source.layout.codedHeight = 2016;
  fixture.request.source.layout.visibleHeight = 2014;
  fixture.request.source.layout.cropLeft = 0;
  fixture.request.source.layout.cropRight = 0;
  fixture.request.source.layout.visibleWidth = 3840;
  fixture.request.visibleCrop = {};
  fixture.request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  fixture.request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  fixture.request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  fixture.request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  fixture.request.desiredOutput.renderTarget.luminanceSource =
      HdrOutputLuminanceSource::ACTIVE_DISPLAY;

  DirectVideoExecutionAuthorization authorization;
  authorization.identity = fixture.request.identity;
  authorization.handle = fixture.request.handle;
  authorization.source = fixture.request.source;
  authorization.desiredOutput = fixture.request.desiredOutput;
  authorization.disposition = PolicyDisposition::SUPPORTED;
  authorization.execution = ColorExecutionDisposition::DIRECT;
  authorization.rendererGeneration = fixture.request.rendererGeneration;
  authorization.rendererExecutionGeneration = fixture.request.rendererExecutionGeneration;
  authorization.displayGeneration = fixture.request.displayGeneration;
  authorization.settingsGeneration = fixture.request.settingsGeneration;
  authorization.visibleCrop = fixture.request.visibleCrop;

  const auto result = BuildDirect(fixture, authorization);
  EXPECT_EQ(result.status, LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR);
  EXPECT_STREQ(result.rejectionPredicate, "HARDWARE_ALLOCATION_BELOW_CODED_EXTENT");
}

TEST(LibplaceboSourceFrameBuilderTest, OrdinaryHdr10AndSdrDirectDescriptionsRemainUnchanged)
{
  for (const auto format : {AV_PIX_FMT_P010LE, AV_PIX_FMT_NV12})
  {
    ImportedSlot fixture{format};
    DirectVideoExecutionAuthorization authorization;
    authorization.identity = fixture.request.identity;
    authorization.handle = fixture.request.handle;
    authorization.source = fixture.request.source;
    authorization.desiredOutput = fixture.request.desiredOutput;
    authorization.disposition = PolicyDisposition::SUPPORTED;
    authorization.execution = ColorExecutionDisposition::DIRECT;
    authorization.rendererGeneration = fixture.request.rendererGeneration;
    authorization.rendererExecutionGeneration = fixture.request.rendererExecutionGeneration;
    authorization.displayGeneration = fixture.request.displayGeneration;
    authorization.settingsGeneration = fixture.request.settingsGeneration;
    authorization.visibleCrop = fixture.request.visibleCrop;

    if (format == AV_PIX_FMT_P010LE)
    {
      authorization.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
      authorization.desiredOutput.mode = VideoOutputMode::HDR_PQ;
      authorization.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
      authorization.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
      authorization.desiredOutput.renderTarget.luminanceSource =
          HdrOutputLuminanceSource::ACTIVE_DISPLAY;
    }
    else
    {
      authorization.desiredOutput.encoding = OutputEncoding::SDR_BT709;
      authorization.desiredOutput.mode = VideoOutputMode::SDR;
    }

    ASSERT_TRUE(authorization.IsGenerationQualified());
    const auto result = BuildDirect(fixture, authorization);
    ASSERT_TRUE(result.IsSuccess());
    EXPECT_EQ(result.prepared->Frames().front().Frame().repr.dovi, nullptr);
    EXPECT_EQ(result.prepared->Frames().front().Frame().color.transfer,
              format == AV_PIX_FMT_P010LE ? PL_COLOR_TRC_PQ : PL_COLOR_TRC_BT_1886);
  }
}
