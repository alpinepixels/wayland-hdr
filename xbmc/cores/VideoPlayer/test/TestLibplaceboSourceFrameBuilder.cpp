/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboSourceFrameBuilder.h"

#include <array>
#include <cstdint>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
GraphicsExecutionContextIdentity Context(uint64_t generation = 17)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity::UNKNOWN, generation};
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
  request.source.layout = {
      VideoSourceLayoutKind::SOFTWARE_PLANES,
      16,
      8,
      1,
      0,
      1,
      0,
      14,
      8,
      16,
      8,
      format,
      planeCount,
      sampleDepth,
      storageDepth,
      {sampleDepth, storageDepth, bitShift,
       p010 ? VideoSamplePacking::MSB_ALIGNED : VideoSamplePacking::LSB_ALIGNED}};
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

LibplaceboImportedResourceBundle MakeBundle(const VideoColorRenderRequest& request,
                                            const PresentationResourceLease& resource,
                                            const GraphicsExecutionContextIdentity& context)
{
  LibplaceboImportedResourceLayout layout;
  layout.sourceLayoutKind = VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = request.source.layout.decodedWidth;
  layout.decodedHeight = request.source.layout.decodedHeight;
  layout.sampleDepth = request.source.layout.packing.sampleDepth;
  layout.storageDepth = request.source.layout.packing.storageDepth;
  layout.bitShift = request.source.layout.packing.bitShift;
  layout.planes = {
      {0, 16, 8, 1, {PL_CHANNEL_Y, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}}};
  std::vector<LibplaceboImportedImageDescriptor> images{{0, 16, 8}};
  if (request.source.layout.planeCount == 2)
  {
    layout.planes.push_back(
        {1, 8, 4, 2, {PL_CHANNEL_CB, PL_CHANNEL_CR, PL_CHANNEL_NONE, PL_CHANNEL_NONE}});
    images.push_back({1, 8, 4});
  }
  else if (request.source.layout.planeCount == 3)
  {
    layout.planes.push_back(
        {1, 8, 4, 1, {PL_CHANNEL_CB, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}});
    layout.planes.push_back(
        {2, 8, 4, 1, {PL_CHANNEL_CR, PL_CHANNEL_NONE, PL_CHANNEL_NONE, PL_CHANNEL_NONE}});
    images.push_back({1, 8, 4});
    images.push_back({2, 8, 4});
  }
  LibplaceboImportedResourceBundle bundle{
      resource,
      context,
      LibplaceboFrameImporterKind::SOFTWARE,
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
  return bundle;
}

class CTrackingImporter final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override
  {
    return LibplaceboFrameImporterKind::SOFTWARE;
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
};

struct ImportedSlot
{
  VideoColorRenderRequest request;
  PresentationResourceSet resources;
  CLibplaceboRendererSlots slots{1};
  CTrackingImporter importer;
  RendererSlotHandle slot;

  explicit ImportedSlot(AVPixelFormat format = AV_PIX_FMT_P010LE)
    : request(MakeRequest(format)),
      resources(PresentationResourceSet::SinglePrimary(request.identity, request.handle))
  {
    const auto reserved = slots.ReserveCurrentExecution(resources, Context());
    EXPECT_TRUE(reserved.IsAccepted());
    slot = reserved.handle;
    auto bundle = MakeBundle(request, resources.primary, Context());
    EXPECT_EQ(slots.AttachImportedResource(slot, resources.primary, Context(), bundle, importer,
                                           Backend()),
              RendererSlotImportStatus::ACCEPTED);
  }

  RendererSlotBorrowResult Borrow()
  {
    return slots.AcquireImportedResourceBorrow(slot, request.identity, resources.primary,
                                               Context());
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
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  CLibplaceboSourceFrameBuilder builder;
  auto result = builder.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  const auto& frame = result.prepared->Frames().front().Frame();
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
  ASSERT_TRUE(fixture.request.source.IsStructurallyValid());
  auto borrowed = fixture.Borrow();
  ASSERT_TRUE(borrowed.IsAccepted());

  const auto result =
      CLibplaceboSourceFrameBuilder{}.BuildPrimary({std::move(*borrowed.borrow), &fixture.request});

  ASSERT_TRUE(result.IsSuccess());
  const auto& frame = result.prepared->Frames().front().Frame();
  EXPECT_EQ(frame.repr.sys, PL_COLOR_SYSTEM_DOLBYVISION);
  EXPECT_NE(frame.repr.dovi, nullptr);
  EXPECT_EQ(frame.color.transfer, PL_COLOR_TRC_PQ);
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
  authorization.reason = PolicyReason::DV_OPTIONAL_RESHAPE_SKIPPED;
  ASSERT_TRUE(authorization.IsGenerationQualified());

  const auto result = BuildDirect(fixture, authorization);

  ASSERT_TRUE(result.IsSuccess());
  EXPECT_EQ(result.prepared->Frames().front().Frame().repr.dovi, nullptr);
  EXPECT_EQ(result.prepared->Frames().front().Frame().color.transfer, PL_COLOR_TRC_PQ);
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
