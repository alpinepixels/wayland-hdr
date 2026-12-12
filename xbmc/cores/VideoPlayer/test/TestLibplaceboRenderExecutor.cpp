/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderExecutor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/OpenGLLibplaceboRenderTargetProvider.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log;
int g_gpu;
int g_renderer;
pl_fmt_t g_format{};
pl_tex_t g_targetTexture{};

pl_log Log()
{
  return reinterpret_cast<pl_log>(&g_log);
}

pl_gpu Gpu()
{
  return reinterpret_cast<pl_gpu>(&g_gpu);
}

GraphicsExecutionContextIdentity Context(uint64_t generation = 41)
{
  return {GraphicsBackendType::OPENGL, GraphicsPhysicalDeviceIdentity{7}, generation};
}

LibplaceboExecutionDomain Domain(uint64_t generation = 41)
{
  return {LibplaceboExecutionDomainKind::CONTEXT_AFFINE, generation};
}

class Backend final : public ILibplaceboBackend
{
public:
  Backend()
  {
    m_snapshot = {Log(), Gpu(), Context(), {}, true, Domain()};
    m_snapshot.capabilities.explicitCompletionEvidence = true;
  }

  LibplaceboBackendSnapshot Snapshot() const override { return m_snapshot; }
  LibplaceboBackendExecutionLease AcquireExecutionLease(
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain) const override
  {
    if (!m_snapshot.IsReady())
      return {{}, {}, LibplaceboExecutionLeaseStatus::BACKEND_OR_DEVICE_LOST};
    if (m_snapshot.executionContext != context || m_snapshot.executionDomain != domain)
      return {m_snapshot.executionContext, m_snapshot.executionDomain,
              LibplaceboExecutionLeaseStatus::STALE_CONTEXT};
    return {context, domain, LibplaceboExecutionLeaseStatus::ACCEPTED};
  }
  void Shutdown() override {}

private:
  LibplaceboBackendSnapshot m_snapshot;
};

struct RenderObservation
{
  uint32_t renders{};
  bool succeeds{true};

  // Q2C.4C copies only call-scoped scalar execution facts. Never retain the
  // pl_frame/pl_render_params pointers beyond the fake pl_render_image call.
  decltype(pl_frame{}.field) sourceField{PL_FIELD_NONE};
  decltype(pl_frame{}.first_field) sourceFirstField{PL_FIELD_NONE};
  bool hasDeinterlaceParams{};
  bool usesBob{};
  bool hasDolbyVision{};
  bool hasEnhancementLayer{};
  unsigned compositionAdmissions{};
  bool admitComposition{true};
  unsigned executionFinalizes{};
};

RenderObservation g_render;

pl_renderer CreateRenderer(pl_log, pl_gpu)
{
  return reinterpret_cast<pl_renderer>(&g_renderer);
}

void DestroyRenderer(pl_renderer* renderer)
{
  *renderer = nullptr;
}

bool Render(pl_renderer,
            const pl_frame* source,
            const pl_frame*,
            const pl_render_params* params)
{
  ++g_render.renders;

  if (source != nullptr)
  {
    g_render.sourceField = source->field;
    g_render.sourceFirstField = source->first_field;
    g_render.hasDolbyVision = source->repr.dovi != nullptr;
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
    g_render.hasEnhancementLayer = source->enhancement_layer != nullptr;
#endif
  }

  g_render.hasDeinterlaceParams =
      params != nullptr && params->deinterlace_params != nullptr;
  g_render.usesBob =
      g_render.hasDeinterlaceParams &&
      params->deinterlace_params->algo == PL_DEINTERLACE_BOB;

  return g_render.succeeds;
}

pl_fmt FindFormat(pl_gpu, enum pl_fmt_type, int, int, int, enum pl_fmt_caps)
{
  return &g_format;
}

pl_tex CreateTexture(pl_gpu, const pl_tex_params* params)
{
  g_targetTexture = {};
  g_targetTexture.params = *params;
  return &g_targetTexture;
}

void DestroyTexture(pl_gpu, pl_tex* texture)
{
  *texture = nullptr;
}

VideoColorRenderRequest Request()
{
  VideoColorRenderRequest request;
  request.identity = {3, 5, 7};
  request.handle = {0, 11};
  request.rendererGeneration = 13;
  request.rendererExecutionGeneration = 17;
  request.displayGeneration = 19;
  request.settingsGeneration = 23;
  request.disposition = PolicyDisposition::SUPPORTED;
  request.execution = ColorExecutionDisposition::QUALIFIED;
  request.safeFallbackExecution = SafeFallbackExecution::NONE;
  request.processing.path = ProcessingPath::COLOR_PROCESSOR;
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::NONE;
  request.processing.toneMap = ToneMapMode::NONE;
  request.processing.dynamicMetadata = DynamicMetadataMode::NONE;
  request.processing.colorMap.mode = VideoColorMapMode::LIBPLACEBO_DEFAULTS;
  request.processing.colorMap.toneMapMethod = VideoToneMapMethod::OFF;
  request.processing.colorMap.toneMapParameter = 1.0;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::DISABLED;
  request.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  request.desiredOutput.mode = VideoOutputMode::SDR;
  request.source.classification = VideoSourceClassification::SDR;
  request.source.encoding = {AVCOL_PRI_BT709, AVCOL_TRC_BT709, AVCOL_SPC_BT709,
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
  request.source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  request.source.layout.planeCount = 2;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {
      10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  request.visibleCrop = {1, 0, 1, 0};
  request.importedLayout.importedTextureCount = 2;
  request.importedLayout.libplaceboPlaneCount = 2;
  request.importedLayout.planes[0] = {1, 0, 0};
  request.importedLayout.planes[1] = {2, 1, 1};
  request.importedLayout.packing = request.source.layout.packing;
  return request;
}

void ConfigureQualifiedProfile5(VideoColorRenderRequest& request)
{
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_5;
  request.source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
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
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::REQUIRED;
  request.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
}

void ConfigureQualifiedProfile7Mel(VideoColorRenderRequest& request)
{
  ConfigureQualifiedProfile5(request);
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  request.source.dolbyVision = {7,
                                9,
                                1,
                                true,
                                true,
                                DolbyVisionResidualRequirement::NONE,
                                DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
}

class Lifetime final : public IImportedSourceLifetime
{
public:
  explicit Lifetime(uint32_t& destroys) : m_destroys(destroys) {}
  ~Lifetime() override { ++m_destroys; }

private:
  uint32_t& m_destroys;
};

class Importer final : public ILibplaceboFrameImporter
{
public:
  LibplaceboFrameImporterKind Kind() const override { return kind; }
  LibplaceboFrameImportAdmission CanImport(const LibplaceboFrameImportRequest&) const override
  {
    return LibplaceboFrameImportAdmission::UNSUPPORTED_SOURCE;
  }
  LibplaceboFrameImportResult Import(const LibplaceboFrameImportRequest&) override { return {}; }
  LibplaceboOperationStatus Retire(LibplaceboImportedResourceBundle& imported,
                                   const LibplaceboBackendSnapshot&) override
  {
    ++retireCalls;
    imported.planes.clear();
    imported.images.clear();
    return LibplaceboOperationStatus::SUCCESS;
  }

  uint32_t retireCalls{};
  LibplaceboFrameImporterKind kind{LibplaceboFrameImporterKind::SOFTWARE};
};

LibplaceboImportedResourceBundle Imported(const VideoColorRenderRequest& request,
                                          const PresentationResourceLease& resource,
                                          uint32_t& lifetimeDestroys,
                                          bool vaapi)
{
  LibplaceboImportedResourceLayout layout;
  layout.sourceLayoutKind =
      vaapi ? VideoSourceLayoutKind::HARDWARE_PLANES : VideoSourceLayoutKind::SOFTWARE_PLANES;
  layout.decodedWidth = 16;
  layout.decodedHeight = 8;
  layout.sampleDepth = 10;
  layout.storageDepth = 16;
  layout.bitShift = 6;
  layout.planes = {{0, 16, 8, 1, {PL_CHANNEL_Y}}, {1, 8, 4, 2, {PL_CHANNEL_CB, PL_CHANNEL_CR}}};
  LibplaceboImportedResourceBundle imported{
      resource,
      Context(),
      vaapi ? LibplaceboFrameImporterKind::VAAPI : LibplaceboFrameImporterKind::SOFTWARE,
      {{0, 16, 8}, {1, 8, 4}},
      LibplaceboImportedResourceRetirementObligation::IMPORTER_RELEASE_REQUIRED,
      std::move(layout),
      std::nullopt,
      std::make_unique<Lifetime>(lifetimeDestroys)};
  for (std::size_t index = 0; index < imported.images.size(); ++index)
  {
    auto& plane = imported.planes.emplace_back();
    plane.descriptor = imported.images[index];
    plane.texture = reinterpret_cast<pl_tex>(uintptr_t{100 + index});
    plane.plane.texture = plane.texture;
    plane.plane.components = index == 0 ? 1 : 2;
    plane.plane.component_mapping[0] = index == 0 ? PL_CHANNEL_Y : PL_CHANNEL_CB;
    plane.plane.component_mapping[1] = index == 0 ? PL_CHANNEL_NONE : PL_CHANNEL_CR;
  }
  return imported;
}

class CompletionProvider final : public IRendererCompletionProvider
{
public:
  RendererCompletionReservationResult Reserve(const RendererCompletionKey& key,
                                              const GraphicsExecutionContextIdentity& context,
                                              const LibplaceboExecutionDomain& domain) override
  {
    ++reserveCalls;
    if (reserveFails)
      return {RendererCompletionProviderStatus::RETRY_LATER, {}};
    reservation = {key, context, domain, ++m_generation};
    state = RendererCompletionReservationState::RESERVED_PRE_ISSUE;
    return {RendererCompletionProviderStatus::SUCCESS, reservation};
  }
  RendererCompletionProviderStatus CancelPreIssue(
      const RendererCompletionReservation& candidate) override
  {
    ++cancelCalls;
    if (candidate != reservation || state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
      return RendererCompletionProviderStatus::INVALID_STATE;
    state = RendererCompletionReservationState::INVALID;
    return RendererCompletionProviderStatus::SUCCESS;
  }
  RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& candidate) override
  {
    ++attachCalls;
    if (candidate != reservation || state != RendererCompletionReservationState::RESERVED_PRE_ISSUE)
      return RendererCompletionProviderStatus::INVALID_STATE;
    state = attachFails ? RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE
                        : RendererCompletionReservationState::ATTACHED_PENDING;
    return attachFails ? RendererCompletionProviderStatus::ATTACH_FAILED_AFTER_ISSUE
                       : RendererCompletionProviderStatus::SUCCESS;
  }
  RendererCompletionPollBatch Poll(const GraphicsExecutionContextIdentity& context,
                                   const LibplaceboExecutionDomain& domain) override
  {
    ++pollCalls;
    if (context != reservation.executionContext || domain != reservation.executionDomain)
      return {RendererCompletionProviderStatus::STALE_CONTEXT, {}};
    if (state == RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE)
      return {RendererCompletionProviderStatus::SUCCESS,
              {{reservation, RendererCompletionPollDisposition::CONTAINED_EVIDENCE_UNAVAILABLE}}};
    if (state != RendererCompletionReservationState::ATTACHED_PENDING &&
        state != RendererCompletionReservationState::TERMINAL)
      return {};
    if (complete)
      state = RendererCompletionReservationState::TERMINAL;
    return {RendererCompletionProviderStatus::SUCCESS,
            {{reservation, complete ? RendererCompletionPollDisposition::COMPLETE
                                    : RendererCompletionPollDisposition::PENDING}}};
  }
  RendererCompletionProviderStatus RemoveTerminal(
      const RendererCompletionReservation& candidate) override
  {
    ++removeCalls;
    if (candidate != reservation || state != RendererCompletionReservationState::TERMINAL)
      return RendererCompletionProviderStatus::INVALID_STATE;
    state = RendererCompletionReservationState::INVALID;
    return RendererCompletionProviderStatus::SUCCESS;
  }
  RendererCompletionRegistrySnapshot Snapshot() const override
  {
    return {1, state == RendererCompletionReservationState::INVALID ? 0U : 1U,
            state == RendererCompletionReservationState::ATTACHED_PENDING ? 1U : 0U,
            state == RendererCompletionReservationState::ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE ? 1U
                                                                                             : 0U};
  }

  bool reserveFails{};
  bool attachFails{};
  bool complete{};
  uint32_t reserveCalls{};
  uint32_t cancelCalls{};
  uint32_t attachCalls{};
  uint32_t pollCalls{};
  uint32_t removeCalls{};

private:
  uint64_t m_generation{};
  RendererCompletionReservation reservation;
  RendererCompletionReservationState state{RendererCompletionReservationState::INVALID};
};

struct Scene
{
  VideoColorRenderRequest request{Request()};
  PresentationResourceSet resources{
      PresentationResourceSet::SinglePrimary(request.identity, request.handle)};
  Backend backend;
  CLibplaceboRendererSlots slots{1};
  Importer importer;
  uint32_t lifetimeDestroys{};
  RendererSlotHandle slot;
  std::unique_ptr<LibplaceboRenderTargetResource> target;
  CLibplaceboRenderCore core{{CreateRenderer, DestroyRenderer, Render}};

  explicit Scene(bool vaapi = false, bool layered = false)
  {
    if (vaapi)
      request.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
    g_format = {};
    g_format.type = PL_FMT_FLOAT;
    g_format.num_components = 4;
    g_format.num_planes = 0;
    g_format.opaque = false;
    g_format.component_depth[0] = 16;
    g_format.component_depth[1] = 16;
    g_format.component_depth[2] = 16;
    g_format.component_depth[3] = 16;
    g_format.sample_order[0] = 0;
    g_format.sample_order[1] = 1;
    g_format.sample_order[2] = 2;
    g_format.sample_order[3] = 3;
    g_format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE);
    if (layered)
      resources.auxiliaryResources.push_back(
          {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt, {{101, 3}}});
    const auto reservation = layered ? slots.ReserveCurrentLayeredExecution(resources, Context())
                                     : slots.ReserveCurrentExecution(resources, Context());
    EXPECT_TRUE(reservation.IsAccepted());
    slot = reservation.handle;
    importer.kind =
        vaapi ? LibplaceboFrameImporterKind::VAAPI : LibplaceboFrameImporterKind::SOFTWARE;
    auto imported = Imported(request, resources.primary, lifetimeDestroys, vaapi);
    EXPECT_EQ(slots.AttachImportedResource(slot, resources.primary, Context(), imported, importer,
                                           backend.Snapshot()),
              RendererSlotImportStatus::ACCEPTED);
    if (layered)
    {
      auto enhancement = Imported(request, resources.auxiliaryResources.front(), lifetimeDestroys, false);
      EXPECT_EQ(slots.AttachImportedResource(slot, resources.auxiliaryResources.front(), Context(),
                                             enhancement, importer, backend.Snapshot()),
                RendererSlotImportStatus::ACCEPTED);
    }
    COpenGLLibplaceboRenderTargetProvider provider{{FindFormat, CreateTexture, DestroyTexture}};
    auto created = provider.Create(
        backend.Snapshot(), {Context(), 16, 8, LibplaceboRenderTargetFormat::FLOAT_RGBA_16});
    EXPECT_EQ(created.status, LibplaceboRenderTargetStatus::SUCCESS);
    target = std::move(created.target);
    EXPECT_TRUE(core.Initialize(backend.Snapshot()));
  }
};

void ConfigureQualifiedProfile7Fel(VideoColorRenderRequest& request)
{
  ConfigureQualifiedProfile7Mel(request);
  request.source.dolbyVision->residualRequirement = DolbyVisionResidualRequirement::REQUIRED;
  auto& reshape = request.source.dolbyVisionReshape;
  reshape.residualDisabled = false;
  reshape.hasNlq = true;
  reshape.horizontalPartitions = 1;
  reshape.verticalPartitions = 1;
  reshape.nlqPivots = {1, 2};
  for (auto& component : reshape.nlq)
    component = {4, 2, 8, 6};
}

QualifiedVideoExecution Profile7FelExecution(const VideoColorRenderRequest& request)
{
  QualifiedVideoExecutionContributors contributors;
  contributors.primary = {101, request.identity.timelineGeneration};
  contributors.enhancement = {{101, request.identity.timelineGeneration}, 3, 0.0, 0.0,
                              std::nullopt};
  return QualifiedVideoExecution::Process(request, contributors);
}

void SetInterlacedBobRequirement(VideoColorRenderRequest& request, bool topFirst = true)
{
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, topFirst);
  request.scanMode = SourceScanMode::INTERLACED;
  request.fieldRequirement = MakeVideoFieldProcessingRequirement(
      sourceScan, MakeVideoExecutionScanStateFromSource(sourceScan),
      MakeVideoSourceTemporalState(30000, 1001, false, false, 0),
      VideoScanDeinterlaceIntent::RENDER_BOB, request.identity, 0);
}
} // namespace

TEST(LibplaceboRenderExecutorTest,
     FieldRealizationTopField0ReachesOneExactLibplaceboCall)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto execution =
      QualifiedVideoExecution::Process(scene.request);
  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::TOP,
      RendererFieldPass::FIELD0};

  const auto result =
      executor.ExecutePrimary(scene.backend,
                              scene.core,
                              completion,
                              scene.slots,
                              *scene.target,
                              scene.slot,
                              scene.request.identity,
                              scene.resources.primary,
                              execution,
                              realization);

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion.has_value());

  // One ExecutePrimary invocation must carry one internally consistent
  // realization through work identity, source description and render params.
  ASSERT_EQ(g_render.renders, 1U);

  EXPECT_EQ(result.work.fieldRealization, realization);
  EXPECT_EQ(result.work.fieldRealization.field,
            RendererFieldSelection::TOP);
  EXPECT_EQ(result.work.fieldRealization.pass,
            RendererFieldPass::FIELD0);

  EXPECT_EQ(g_render.sourceField, PL_FIELD_TOP);
  EXPECT_EQ(g_render.sourceFirstField, PL_FIELD_TOP);

  EXPECT_TRUE(g_render.hasDeinterlaceParams);
  EXPECT_TRUE(g_render.usesBob);
}

TEST(LibplaceboRenderExecutorTest,
     FieldRealizationBottomFirstField0ReachesBobFieldContract)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request, false);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto execution =
      QualifiedVideoExecution::Process(scene.request);
  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::BOTTOM,
      RendererFieldPass::FIELD0};

  const auto result =
      executor.ExecutePrimary(scene.backend,
                              scene.core,
                              completion,
                              scene.slots,
                              *scene.target,
                              scene.slot,
                              scene.request.identity,
                              scene.resources.primary,
                              execution,
                              realization);

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion.has_value());

  // FIELD1 is deliberately tested in a fresh Scene. The target's exact
  // committed-content rules must not obscure the field-realization contract.
  ASSERT_EQ(g_render.renders, 1U);

  EXPECT_EQ(result.work.fieldRealization, realization);
  EXPECT_EQ(result.work.fieldRealization.field,
            RendererFieldSelection::BOTTOM);
  EXPECT_EQ(result.work.fieldRealization.pass,
            RendererFieldPass::FIELD0);

  EXPECT_EQ(g_render.sourceField, PL_FIELD_BOTTOM);
  EXPECT_EQ(g_render.sourceFirstField, PL_FIELD_BOTTOM);

  EXPECT_TRUE(g_render.hasDeinterlaceParams);
  EXPECT_TRUE(g_render.usesBob);
}

TEST(LibplaceboRenderExecutorTest,
     FieldRealizationBottomFirstField1ReachesSecondBobFieldContract)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request, false);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto result = executor.ExecutePrimary(
      scene.backend, scene.core, completion, scene.slots, *scene.target, scene.slot,
      scene.request.identity, scene.resources.primary,
      QualifiedVideoExecution::Process(scene.request),
      {RendererFieldSelection::TOP, RendererFieldPass::FIELD1});

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion.has_value());
  ASSERT_EQ(g_render.renders, 1U);
  EXPECT_EQ(result.work.fieldRealization.field, RendererFieldSelection::TOP);
  EXPECT_EQ(result.work.fieldRealization.pass, RendererFieldPass::FIELD1);
  EXPECT_EQ(g_render.sourceField, PL_FIELD_TOP);
  // TOP/FIELD1 means BOTTOM was the temporal first field for this pair.
  EXPECT_EQ(g_render.sourceFirstField, PL_FIELD_BOTTOM);
  EXPECT_TRUE(g_render.hasDeinterlaceParams);
  EXPECT_TRUE(g_render.usesBob);
}


TEST(LibplaceboRenderExecutorTest,
     InterlacedDirectTopField0ExecutesExactBobContract)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  DirectVideoExecutionAuthorization direct;
  direct.identity = scene.request.identity;
  direct.handle = scene.request.handle;
  direct.source = scene.request.source;
  direct.desiredOutput = scene.request.desiredOutput;
  direct.disposition = PolicyDisposition::SUPPORTED;
  direct.execution = ColorExecutionDisposition::DIRECT;
  direct.safeFallbackExecution = SafeFallbackExecution::NONE;
  direct.reason = PolicyReason::NONE;
  direct.rendererGeneration = scene.request.rendererGeneration;
  direct.rendererExecutionGeneration =
      scene.request.rendererExecutionGeneration;
  direct.displayGeneration = scene.request.displayGeneration;
  direct.settingsGeneration = scene.request.settingsGeneration;
  direct.scanMode = SourceScanMode::INTERLACED;
  direct.fieldRequirement = scene.request.fieldRequirement;
  direct.visibleCrop = scene.request.visibleCrop;
  direct.displayPeakLuminanceNits =
      scene.request.displayPeakLuminanceNits;

  ASSERT_TRUE(direct.IsGenerationQualified());

  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::TOP,
      RendererFieldPass::FIELD0};

  const auto result =
      executor.ExecutePrimary(
          scene.backend,
          scene.core,
          completion,
          scene.slots,
          *scene.target,
          scene.slot,
          direct.identity,
          scene.resources.primary,
          QualifiedVideoExecution::Direct(direct),
          realization);

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion.has_value());
  ASSERT_EQ(g_render.renders, 1U);

  EXPECT_EQ(result.work.fieldRealization, realization);
  EXPECT_EQ(g_render.sourceField, PL_FIELD_TOP);
  EXPECT_EQ(g_render.sourceFirstField, PL_FIELD_TOP);
  EXPECT_TRUE(g_render.hasDeinterlaceParams);
  EXPECT_TRUE(g_render.usesBob);
}

TEST(LibplaceboRenderExecutorTest,
     InterlacedDirectFullFrameReportsExactFieldRouteRejection)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  DirectVideoExecutionAuthorization direct;
  direct.identity = scene.request.identity;
  direct.handle = scene.request.handle;
  direct.source = scene.request.source;
  direct.desiredOutput = scene.request.desiredOutput;
  direct.disposition = PolicyDisposition::SUPPORTED;
  direct.execution = ColorExecutionDisposition::DIRECT;
  direct.safeFallbackExecution = SafeFallbackExecution::NONE;
  direct.reason = PolicyReason::NONE;
  direct.rendererGeneration = scene.request.rendererGeneration;
  direct.rendererExecutionGeneration = scene.request.rendererExecutionGeneration;
  direct.displayGeneration = scene.request.displayGeneration;
  direct.settingsGeneration = scene.request.settingsGeneration;
  direct.scanMode = SourceScanMode::INTERLACED;
  direct.fieldRequirement = scene.request.fieldRequirement;
  direct.visibleCrop = scene.request.visibleCrop;
  direct.displayPeakLuminanceNits = scene.request.displayPeakLuminanceNits;
  ASSERT_TRUE(direct.IsGenerationQualified());

  const auto result = executor.ExecutePrimary(
      scene.backend, scene.core, completion, scene.slots, *scene.target, scene.slot,
      direct.identity, scene.resources.primary, QualifiedVideoExecution::Direct(direct),
      {RendererFieldSelection::FULL, RendererFieldPass::FRAME});

  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_EQ(result.rejectionPredicate, "BOB_PASS_IDENTITY_MISSING");
  EXPECT_FALSE(result.completion.has_value());
  EXPECT_EQ(g_render.renders, 0U);
}

TEST(LibplaceboRenderExecutorTest,
     BobRejectsFieldParityThatDisagreesWithExactSourceDominance)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request, true);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto result = executor.ExecutePrimary(
      scene.backend, scene.core, completion, scene.slots, *scene.target, scene.slot,
      scene.request.identity, scene.resources.primary,
      QualifiedVideoExecution::Process(scene.request),
      {RendererFieldSelection::BOTTOM, RendererFieldPass::FIELD0});

  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_EQ(result.rejectionPredicate, "FIELD_REALIZATION_FIELD_ORDER_MISMATCH");
  EXPECT_FALSE(result.completion.has_value());
  EXPECT_EQ(g_render.renders, 0U);
}

TEST(LibplaceboRenderExecutorTest, BobRejectsMissingExactFieldTimesBeforeRender)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request, true);
  scene.request.fieldRequirement.fieldTimestamps.reset();
  scene.request.fieldRequirement.fieldTimestampAvailability =
      KODI::VIDEO::VideoFieldFactsAvailability::NOT_PROVIDED;
  scene.request.fieldRequirement.fieldTimestampOrigin =
      KODI::VIDEO::VideoFieldFactsOrigin::NONE;
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto result = executor.ExecutePrimary(
      scene.backend, scene.core, completion, scene.slots, *scene.target, scene.slot,
      scene.request.identity, scene.resources.primary,
      QualifiedVideoExecution::Process(scene.request),
      {RendererFieldSelection::TOP, RendererFieldPass::FIELD0});

  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_EQ(result.rejectionPredicate, "FIELD_REQUIREMENT_INCOMPLETE");
  EXPECT_FALSE(result.completion.has_value());
  EXPECT_EQ(g_render.renders, 0U);
}

TEST(LibplaceboRenderExecutorTest,
     DirectSourceDescriptionInvalidRequestRetainsItsPredicateThroughExecutor)
{
  g_render = {};
  Scene scene;
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  DirectVideoExecutionAuthorization direct;
  direct.identity = scene.request.identity;
  direct.handle = scene.request.handle;
  direct.source = scene.request.source;
  direct.source.layout.decodedHeight = 10;
  direct.source.layout.codedHeight = 10;
  direct.source.layout.visibleHeight = 10;
  direct.desiredOutput = scene.request.desiredOutput;
  direct.disposition = PolicyDisposition::SUPPORTED;
  direct.execution = ColorExecutionDisposition::DIRECT;
  direct.safeFallbackExecution = SafeFallbackExecution::NONE;
  direct.rendererGeneration = scene.request.rendererGeneration;
  direct.rendererExecutionGeneration = scene.request.rendererExecutionGeneration;
  direct.displayGeneration = scene.request.displayGeneration;
  direct.settingsGeneration = scene.request.settingsGeneration;
  direct.visibleCrop = scene.request.visibleCrop;
  ASSERT_TRUE(direct.IsGenerationQualified());

  const auto result = executor.ExecutePrimary(
      scene.backend, scene.core, completion, scene.slots, *scene.target, scene.slot,
      direct.identity, scene.resources.primary, QualifiedVideoExecution::Direct(direct));

  EXPECT_EQ(result.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(g_render.renders, 0U);
  EXPECT_EQ(result.rejectionBoundary,
            static_cast<uint16_t>(
                KODI::UTILS::FlightVideoInvalidRequestBoundary::SOURCE_FRAME_DESCRIPTION));
  EXPECT_EQ(result.rejectionPredicate, "SOURCE_DECODED_HEIGHT_MISMATCH");
}

TEST(LibplaceboRenderExecutorTest,
     ProgressivePhysicalFieldPassFailsClosedBeforeRender)
{
  g_render = {};
  Scene scene;
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  ASSERT_EQ(scene.request.scanMode, SourceScanMode::PROGRESSIVE);

  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::TOP,
      RendererFieldPass::FIELD0};

  const auto result =
      executor.ExecutePrimary(
          scene.backend,
          scene.core,
          completion,
          scene.slots,
          *scene.target,
          scene.slot,
          scene.request.identity,
          scene.resources.primary,
          QualifiedVideoExecution::Process(scene.request),
          realization);

  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_FALSE(result.completion.has_value());
  EXPECT_EQ(g_render.renders, 0U);
}

TEST(LibplaceboRenderExecutorTest,
     InterlacedFullFrameFailsClosedBeforeRender)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::FULL,
      RendererFieldPass::FRAME};

  const auto result =
      executor.ExecutePrimary(
          scene.backend,
          scene.core,
          completion,
          scene.slots,
          *scene.target,
          scene.slot,
          scene.request.identity,
          scene.resources.primary,
          QualifiedVideoExecution::Process(scene.request),
          realization);

  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_FALSE(result.completion.has_value());
  EXPECT_EQ(g_render.renders, 0U);
}

TEST(LibplaceboRenderExecutorTest,
     InterlacedPhysicalFieldWithoutPassFailsClosedBeforeRender)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::TOP,
      RendererFieldPass::FRAME};

  const auto result =
      executor.ExecutePrimary(
          scene.backend,
          scene.core,
          completion,
          scene.slots,
          *scene.target,
          scene.slot,
          scene.request.identity,
          scene.resources.primary,
          QualifiedVideoExecution::Process(scene.request),
          realization);

  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_FALSE(result.completion.has_value());
  EXPECT_EQ(g_render.renders, 0U);
}

TEST(LibplaceboRenderExecutorTest,
     CompletionReservesBeforeRenderAndFinalCompletionRetiresTheExactVaapiSourceLifetime)
{
  g_render = {};
  Scene scene{true};
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, scene.request);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion);
  EXPECT_EQ(g_render.renders, 1U);
  EXPECT_EQ(completion.reserveCalls, 1U);
  EXPECT_EQ(completion.attachCalls, 1U);
  ASSERT_TRUE(scene.target->CurrentContent());
  EXPECT_TRUE(scene.target->CurrentContent()->IsPresentable());

  ASSERT_EQ(scene.slots.Retire(scene.slot, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(scene.slots.RetireImportedResource(scene.slot, scene.resources.primary,
                                               scene.backend.Snapshot(), scene.importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(scene.lifetimeDestroys, 0U);

  EXPECT_EQ(
      executor.MaintainCompletions(scene.backend, completion, scene.slots, *scene.target).status,
      RendererCompletionReconcileStatus::PENDING);
  completion.complete = true;
  EXPECT_EQ(
      executor.MaintainCompletions(scene.backend, completion, scene.slots, *scene.target).completed,
      1U);
  EXPECT_EQ(scene.slots.RetireImportedResource(scene.slot, scene.resources.primary,
                                               scene.backend.Snapshot(), scene.importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(scene.importer.retireCalls, 1U);
  EXPECT_EQ(scene.lifetimeDestroys, 1U);
}

TEST(LibplaceboRenderExecutorTest,
     Profile7MelIssuesExactWorkWithDoviAndRetiresOnlyAfterCompletion)
{
  g_render = {};
  Scene scene{true};
  ConfigureQualifiedProfile7Mel(scene.request);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto execution = QualifiedVideoExecution::Process(scene.request);
  ASSERT_TRUE(execution.IsGenerationQualified());
  ASSERT_EQ(scene.request.source.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_7);

  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, execution);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion);
  EXPECT_NE(result.work.workGeneration, 0U);
  EXPECT_EQ(g_render.renders, 1U);
  EXPECT_TRUE(g_render.hasDolbyVision);

  ASSERT_EQ(scene.slots.Retire(scene.slot, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(scene.slots.RetireImportedResource(scene.slot, scene.resources.primary,
                                               scene.backend.Snapshot(), scene.importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(scene.lifetimeDestroys, 0U);
  completion.complete = true;
  EXPECT_EQ(executor.MaintainCompletions(scene.backend, completion, scene.slots, *scene.target).completed,
            1U);
  EXPECT_EQ(scene.slots.RetireImportedResource(scene.slot, scene.resources.primary,
                                               scene.backend.Snapshot(), scene.importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(scene.lifetimeDestroys, 1U);
}

TEST(LibplaceboRenderExecutorTest,
     Profile5IssuesOneSingleLayerDoviWorkAndRetiresOnlyAfterCompletion)
{
  g_render = {};
  Scene scene{true};
  ConfigureQualifiedProfile5(scene.request);
  // Profile 5 frequently has no trustworthy container colour triplet. Its
  // qualified RPU reshape, not an invented SDR interpretation, supplies the
  // libplacebo DOVI/PQ representation.
  scene.request.source.encoding = {AVCOL_PRI_UNSPECIFIED, AVCOL_TRC_UNSPECIFIED,
                                   AVCOL_SPC_UNSPECIFIED, VideoColorRange::UNKNOWN,
                                   AVCHROMA_LOC_UNSPECIFIED};
  ASSERT_TRUE(scene.request.source.IsStructurallyValid());
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto execution = QualifiedVideoExecution::Process(scene.request);
  ASSERT_TRUE(execution.IsGenerationQualified());
  ASSERT_EQ(scene.request.source.classification, VideoSourceClassification::DOLBY_VISION_PROFILE_5);

  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, execution);
  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion);
  EXPECT_NE(result.work.workGeneration, 0U);
  EXPECT_EQ(g_render.renders, 1U);
  EXPECT_TRUE(g_render.hasDolbyVision);
  EXPECT_FALSE(g_render.hasEnhancementLayer);

  ASSERT_EQ(scene.slots.Retire(scene.slot, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(scene.slots.RetireImportedResource(scene.slot, scene.resources.primary,
                                               scene.backend.Snapshot(), scene.importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
  EXPECT_EQ(scene.lifetimeDestroys, 0U);
  completion.complete = true;
  EXPECT_EQ(executor.MaintainCompletions(scene.backend, completion, scene.slots, *scene.target).completed,
            1U);
  EXPECT_EQ(scene.slots.RetireImportedResource(scene.slot, scene.resources.primary,
                                               scene.backend.Snapshot(), scene.importer),
            RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(scene.importer.retireCalls, 1U);
  EXPECT_EQ(scene.lifetimeDestroys, 1U);
}

TEST(LibplaceboRenderExecutorTest,
     QualifiedProfile7FelIssuesOnePrimaryRenderWithExactEnhancementLayer)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  g_render = {};
  Scene scene{false, true};
  ConfigureQualifiedProfile7Fel(scene.request);
  const auto execution = Profile7FelExecution(scene.request);
  ASSERT_TRUE(execution.IsGenerationQualified());
  ASSERT_TRUE(IsS084DolbyVisionFelProcessingAdmitted(scene.request));

  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;
  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, execution);

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion);
  EXPECT_EQ(g_render.renders, 1U);
  EXPECT_TRUE(g_render.hasDolbyVision);
  EXPECT_TRUE(g_render.hasEnhancementLayer);

  const auto snapshot = scene.slots.Snapshot(scene.slot);
  ASSERT_TRUE(snapshot);
  ASSERT_EQ(snapshot->resourceStates.size(), 2U);
  EXPECT_EQ(snapshot->resourceStates[0].renderWork.size(), 1U);
  EXPECT_EQ(snapshot->resourceStates[1].renderWork.size(), 1U);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboRenderExecutorTest, QualifiedProfile7FelWithoutExactEnhancementFailsClosed)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  g_render = {};
  Scene scene;
  ConfigureQualifiedProfile7Fel(scene.request);
  const auto execution = Profile7FelExecution(scene.request);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, execution);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::STALE_RESOURCE);
  EXPECT_FALSE(result.completion);
  EXPECT_EQ(g_render.renders, 0U);
  EXPECT_EQ(completion.reserveCalls, 0U);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboRenderExecutorTest, Profile7ResidualOrNlqCannotIssueMelWork)
{
  for (const bool nlq : {false, true})
  {
    g_render = {};
    Scene scene;
    ConfigureQualifiedProfile7Mel(scene.request);
    if (nlq)
      scene.request.source.dolbyVisionReshape.hasNlq = true;
    else
    {
      scene.request.source.dolbyVision->residualRequirement =
          DolbyVisionResidualRequirement::REQUIRED;
      scene.request.source.dolbyVisionReshape.residualDisabled = false;
    }
    CompletionProvider completion;
    CLibplaceboRenderExecutor executor;

    const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                                *scene.target, scene.slot, scene.request.identity,
                                                scene.resources.primary,
                                                QualifiedVideoExecution::Process(scene.request));
    EXPECT_NE(result.status, LibplaceboOperationStatus::SUCCESS);
    EXPECT_EQ(result.work.workGeneration, 0U);
    EXPECT_EQ(g_render.renders, 0U);
    EXPECT_EQ(completion.reserveCalls, 0U);
  }
}

TEST(LibplaceboRenderExecutorTest, MismatchedEnhancementContributorCannotIssueRendererWork)
{
  g_render = {};
  Scene scene;
  KODI::VIDEO::QualifiedVideoExecutionContributors contributors;
  contributors.primary = {101, scene.request.identity.timelineGeneration};
  contributors.enhancement = {{102, scene.request.identity.timelineGeneration}, 3, 10.0, 9.5,
                              std::nullopt};
  const auto execution = KODI::VIDEO::QualifiedVideoExecution::Process(scene.request, contributors);
  ASSERT_FALSE(execution.IsGenerationQualified());

  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;
  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, execution);

  EXPECT_EQ(result.status, LibplaceboOperationStatus::UNSUPPORTED);
  EXPECT_FALSE(result.completion);
  EXPECT_EQ(result.work.workGeneration, 0U);
  EXPECT_EQ(completion.reserveCalls, 0U);
  EXPECT_EQ(g_render.renders, 0U);
}

TEST(LibplaceboRenderExecutorTest,
     FalseRenderReturnStillAttachesCompletionAndLeavesContentContained)
{
  g_render = {.renders = 0, .succeeds = false};
  Scene scene;
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, scene.request);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(g_render.renders, 1U);
  EXPECT_EQ(completion.attachCalls, 1U);
  ASSERT_TRUE(scene.target->CurrentContent());
  EXPECT_EQ(scene.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::FAILED_CONTAINMENT);
}

namespace
{
void ConfigureCompositionTarget(Scene& scene)
{
  auto& request = scene.request;
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  OutputEnvironmentSnapshot environment;
  environment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.range = OutputColorRange::FULL;
  environment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  environment.guiReferenceWhiteNits = 146.0F;
  environment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  environment.displayGeneration = request.displayGeneration;
  environment.settingsGeneration = request.settingsGeneration;
  request.outputEnvironment = environment;
  scene.core.SetExecutionApi({
      [](void*, void** transaction) { *transaction = &g_render; return true; },
      [](void*, void*, bool, const LibplaceboRenderExecutionRequest&) {
        ++g_render.executionFinalizes;
        return true;
      },
      nullptr,
      [](void*, pl_tex gui, pl_tex target) {
        ++g_render.compositionAdmissions;
        return gui && target == &g_targetTexture && g_render.admitComposition;
      }});
}

LibplaceboLinearCompositionRequest CompositionInput(pl_tex_t& gui)
{
  gui = g_targetTexture;
  gui.sampler_type = PL_SAMPLER_NORMAL;
  return {Gpu(), &gui, &g_targetTexture, LibplaceboRenderTargetFormat::FLOAT_RGBA_16,
          {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::LINEAR,
           GuiColorDomainQualification::QUALIFIED},
          GuiCompositeAlphaSemantics::Canonical(), LibplaceboGuiRowOrder::MATCH_DESTINATION,
          PL_COLOR_TRC_LINEAR};
}
} // namespace

TEST(LibplaceboRenderExecutorTest, CompositionRejectsForeignDestinationBeforeWorkReservation)
{
  g_render = {};
  Scene scene;
  ConfigureCompositionTarget(scene);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;
  pl_tex_t gui{}, foreign{};
  auto composition = CompositionInput(gui);
  foreign = g_targetTexture;
  composition.targetTexture = &foreign;
  const auto result = executor.ExecutePrimary(
      scene.backend, scene.core, completion, scene.slots, *scene.target, scene.slot,
      scene.request.identity, scene.resources.primary, QualifiedVideoExecution::Process(scene.request),
      {}, nullptr, nullptr, &composition);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(result.rejectionPredicate, "COMPOSITION_DESTINATION_MISMATCH");
  EXPECT_EQ(g_render.renders, 0U);
  EXPECT_EQ(completion.reserveCalls, 0U);
  EXPECT_EQ(result.renderedProduct, LibplaceboRenderedProduct::UNQUALIFIED);
  EXPECT_FALSE(scene.target->CurrentContent());
}

TEST(LibplaceboRenderExecutorTest, CompositionRejectsUnadmittedGuiBeforeRender)
{
  g_render = {};
  g_render.admitComposition = false;
  Scene scene;
  ConfigureCompositionTarget(scene);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;
  pl_tex_t gui{};
  const auto composition = CompositionInput(gui);
  const auto result = executor.ExecutePrimary(
      scene.backend, scene.core, completion, scene.slots, *scene.target, scene.slot,
      scene.request.identity, scene.resources.primary, QualifiedVideoExecution::Process(scene.request),
      {}, nullptr, nullptr, &composition);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::INVALID_REQUEST);
  EXPECT_EQ(result.rejectionPredicate, "COMPOSITION_EXECUTION_NOT_EXACT");
  EXPECT_EQ(g_render.compositionAdmissions, 1U);
  EXPECT_EQ(g_render.renders, 0U);
  EXPECT_EQ(completion.attachCalls, 0U);
  EXPECT_EQ(completion.cancelCalls, 1U);
  EXPECT_FALSE(result.completion);
  EXPECT_EQ(result.renderedProduct, LibplaceboRenderedProduct::UNQUALIFIED);
}

TEST(LibplaceboRenderExecutorTest, MissingCompositionHookRetainsIssuedCompletionAndContainsOutput)
{
  g_render = {};
  Scene scene;
  ConfigureCompositionTarget(scene);
  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;
  pl_tex_t gui{};
  const auto composition = CompositionInput(gui);
  const auto result = executor.ExecutePrimary(
      scene.backend, scene.core, completion, scene.slots, *scene.target, scene.slot,
      scene.request.identity, scene.resources.primary, QualifiedVideoExecution::Process(scene.request),
      {}, nullptr, nullptr, &composition);
  EXPECT_EQ(g_render.compositionAdmissions, 1U);
  EXPECT_EQ(g_render.renders, 1U);
  EXPECT_EQ(g_render.executionFinalizes, 1U);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(result.rejectionPredicate, "COMPOSITION_HOOK_NOT_APPLIED");
  EXPECT_EQ(result.renderedProduct, LibplaceboRenderedProduct::UNQUALIFIED);
  ASSERT_TRUE(result.completion);
  EXPECT_EQ(completion.attachCalls, 1U);
  EXPECT_EQ(completion.cancelCalls, 0U);
  ASSERT_TRUE(scene.target->CurrentContent());
  EXPECT_EQ(scene.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::FAILED_CONTAINMENT);
}

TEST(LibplaceboRenderExecutorTest, CapacityFailureCancelsExactPreIssueWorkBeforeRender)
{
  g_render = {};
  Scene scene;
  CompletionProvider completion;
  completion.reserveFails = true;
  CLibplaceboRenderExecutor executor;

  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, scene.request);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::RETRY_LATER);
  EXPECT_EQ(g_render.renders, 0U);
  EXPECT_EQ(completion.attachCalls, 0U);
  EXPECT_FALSE(scene.target->CurrentContent());
  EXPECT_EQ(scene.target->OutstandingUseCount(), 0U);
  const auto snapshot = scene.slots.Snapshot(scene.slot);
  ASSERT_TRUE(snapshot);
  EXPECT_TRUE(snapshot->resourceStates.front().renderWork.empty());
}

TEST(LibplaceboRenderExecutorTest, AttachFailureAfterRenderContainsSourceAndTarget)
{
  g_render = {};
  Scene scene;
  CompletionProvider completion;
  completion.attachFails = true;
  CLibplaceboRenderExecutor executor;

  const auto result = executor.ExecutePrimary(scene.backend, scene.core, completion, scene.slots,
                                              *scene.target, scene.slot, scene.request.identity,
                                              scene.resources.primary, scene.request);
  EXPECT_EQ(result.status, LibplaceboOperationStatus::BACKEND_ERROR);
  EXPECT_EQ(g_render.renders, 1U);
  EXPECT_EQ(completion.attachCalls, 1U);
  ASSERT_TRUE(scene.target->CurrentContent());
  EXPECT_EQ(scene.target->CurrentContent()->lifecycle,
            RenderTargetContentLifecycle::FAILED_CONTAINMENT);
  EXPECT_EQ(
      executor.MaintainCompletions(scene.backend, completion, scene.slots, *scene.target).status,
      RendererCompletionReconcileStatus::CONTAINED);
  ASSERT_EQ(scene.slots.Retire(scene.slot, Context()), RendererSlotTransitionStatus::ACCEPTED);
  EXPECT_EQ(scene.slots.RetireImportedResource(scene.slot, scene.resources.primary,
                                               scene.backend.Snapshot(), scene.importer),
            RendererSlotTransitionStatus::PENDING_COMPLETION);
}

TEST(LibplaceboRenderExecutorTest,
     RetainedExecutionRendersExactFieldAfterDecoderStagingCleanup)
{
  g_render = {};
  Scene scene;
  SetInterlacedBobRequirement(scene.request);

  VideoPicture picture;
  picture.identity = scene.request.identity;

  const auto execution =
      QualifiedVideoExecution::Process(scene.request);

  ASSERT_TRUE(execution.IsGenerationQualified());

  ASSERT_EQ(
      scene.slots.StageSubmission(
          scene.slot,
          scene.resources.primary,
          Context(),
          picture,
          execution),
      RendererSlotStageStatus::ACCEPTED);

  RendererSlotHandle retainedSlot;
  ASSERT_TRUE(scene.slots.FindRetainedExecution(scene.request.handle, Context(), &retainedSlot));
  EXPECT_EQ(retainedSlot, scene.slot);

  scene.slots.ClearStagedSubmission(scene.slot, Context());

  EXPECT_EQ(
      scene.slots.FindStagedSubmission(
          scene.request.handle,
          Context()),
      nullptr);

  retainedSlot = {};
  const auto retained =
      scene.slots.FindRetainedExecution(
          scene.request.handle,
          Context(),
          &retainedSlot);

  ASSERT_TRUE(retained);
  ASSERT_EQ(retainedSlot, scene.slot);
  ASSERT_NE(retained->Identity(), nullptr);
  ASSERT_NE(retained->Handle(), nullptr);

  // Decoder staging is gone, but the physical import remains renderer-owned
  // and borrowable under the exact slot/presentation/resource lifetime.
  {
    auto importedBorrow =
        scene.slots.AcquireImportedResourceBorrow(
            retainedSlot,
            *retained->Identity(),
            scene.resources.primary,
            Context());

    ASSERT_TRUE(importedBorrow.IsAccepted());
    ASSERT_TRUE(importedBorrow.borrow.has_value());
    EXPECT_TRUE(importedBorrow.borrow->Bundle().IsStructurallyValid());
    EXPECT_TRUE(importedBorrow.borrow->Bundle().HasValidPlanes());
  }

  CompletionProvider completion;
  CLibplaceboRenderExecutor executor;

  const RendererFieldRealizationIdentity realization{
      RendererFieldSelection::BOTTOM,
      RendererFieldPass::FIELD1};

  const auto result =
      executor.ExecutePrimary(
          scene.backend,
          scene.core,
          completion,
          scene.slots,
          *scene.target,
          retainedSlot,
          *retained->Identity(),
          scene.resources.primary,
          *retained,
          realization);

  ASSERT_EQ(result.status, LibplaceboOperationStatus::SUCCESS);
  ASSERT_TRUE(result.completion.has_value());

  EXPECT_EQ(g_render.renders, 1U);

  EXPECT_EQ(result.work.fieldRealization, realization);
  EXPECT_EQ(result.work.fieldRealization.field,
            RendererFieldSelection::BOTTOM);
  EXPECT_EQ(result.work.fieldRealization.pass,
            RendererFieldPass::FIELD1);

  EXPECT_EQ(g_render.sourceField, PL_FIELD_BOTTOM);
  EXPECT_EQ(g_render.sourceFirstField, PL_FIELD_TOP);

  EXPECT_TRUE(g_render.hasDeinterlaceParams);
  EXPECT_TRUE(g_render.usesBob);
}
