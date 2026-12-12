/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFelQ1Diagnostic.h"

#include <array>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

using namespace KODI::VIDEO;
using namespace KODI::VIDEO::LIBPLACEBO;

namespace
{
int g_log;
int g_gpu;
int g_rendererHandles[3];
pl_tex_t g_targetTexture{};
std::array<pl_tex_t, 3> g_diagnosticTextures{};
pl_fmt_t g_format{};
uint32_t g_renderCount{};
uint32_t g_textureCount{};
uint32_t g_finishCount{};
uint32_t g_beginCount{};
uint32_t g_endCount{};
uint32_t g_destroyRendererCount{};
uint32_t g_destroyTextureCount{};
bool g_lastNlq{};
bool g_sourceBorrowHeld{};
bool g_downloadObservedBorrow{};
bool g_allowTextureCreation{true};
bool g_allowDownload{true};
std::array<pl_tex, 3> g_outputTargets{};
std::vector<std::string> g_eventOrder;

VideoColorRenderRequest FelRequest()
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
  request.processing.dolbyVisionReshape = DolbyVisionReshapeMode::REQUIRED;
  request.processing.dynamicMetadata = DynamicMetadataMode::PROCESS;
  request.processing.colorMap.mode = VideoColorMapMode::DISPLAY_PEAK_ADAPTATION;
  request.processing.colorMap.peakDetection = VideoPeakDetectionMode::DISABLED;
  request.desiredOutput.encoding = OutputEncoding::PQ_BT2020;
  request.desiredOutput.mode = VideoOutputMode::HDR_PQ;
  request.desiredOutput.renderTarget.minimumLuminanceNits = 0.005F;
  request.desiredOutput.renderTarget.peakLuminanceNits = 600.0F;
  request.desiredOutput.renderTarget.luminanceSource = HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  request.desiredOutput.renderTarget.mode =
      VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  request.source.classification = VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  request.source.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                             VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  request.source.layout.kind = VideoSourceLayoutKind::HARDWARE_PLANES;
  request.source.layout.decodedWidth = 16;
  request.source.layout.decodedHeight = 8;
  request.source.layout.visibleWidth = 16;
  request.source.layout.visibleHeight = 8;
  request.source.layout.codedWidth = 16;
  request.source.layout.codedHeight = 8;
  request.source.layout.pixelFormat = AV_PIX_FMT_P010LE;
  request.source.layout.planeCount = 2;
  request.source.layout.sampleDepth = 10;
  request.source.layout.storageDepth = 16;
  request.source.layout.packing = {10, 16, 6, VideoSamplePacking::MSB_ALIGNED};
  request.source.dolbyVision = {7, 9, 1, true, true,
                                DolbyVisionResidualRequirement::REQUIRED,
                                DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  request.source.dynamicMetadata.dolbyVisionRpu = {
      DynamicMetadataStatus::VALID, DynamicMetadataRole::PRIMARY, true, {0x01, 0x02, 0x03}};
  auto& reshape = request.source.dolbyVisionReshape;
  reshape.status = DolbyVisionReshapeStatus::COMPLETE;
  reshape.baseLayerBitDepth = 10;
  reshape.enhancementLayerBitDepth = 10;
  reshape.outputBitDepth = 12;
  reshape.residualDisabled = false;
  reshape.hasNlq = true;
  reshape.horizontalPartitions = 1;
  reshape.verticalPartitions = 1;
  reshape.nonlinearOffsets = {0.125, -0.25, 0.375};
  reshape.nonlinearMatrix = {1.0, 0.1, 0.2, 0.3, 1.1, 0.4, 0.5, 0.6, 1.2};
  reshape.linearMatrix = {0.9, 0.08, 0.07, 0.06, 0.8, 0.05, 0.04, 0.03, 0.7};
  reshape.nlqPivots = {1, 2};
  for (auto& component : reshape.components)
  {
    component.pivots = {0.0, 1.0};
    DolbyVisionReshapePiece piece;
    piece.polynomial.order = 1;
    piece.polynomial.coefficients = {0.0, 1.0, 0.0};
    component.pieces.emplace_back(piece);
  }
  for (auto& component : reshape.nlq)
    component = {4, 2, 8, 6};
  request.source.dolbyVisionLuminance = {true, 7, 3079, 0.758F, 0.321F};
  return request;
}

pl_renderer CreateRenderer(pl_log, pl_gpu)
{
  return reinterpret_cast<pl_renderer>(&g_rendererHandles[g_renderCount]);
}

void DestroyRenderer(pl_renderer* renderer)
{
  ++g_destroyRendererCount;
  *renderer = nullptr;
}

pl_tex CreateTexture(pl_gpu, const pl_tex_params* params)
{
  const auto index = g_textureCount++;
  if (!g_allowTextureCreation)
    return nullptr;
  g_diagnosticTextures[index] = {};
  g_diagnosticTextures[index].params = *params;
  return &g_diagnosticTextures[index];
}

void DestroyTexture(pl_gpu, pl_tex* texture)
{
  ++g_destroyTextureCount;
  *texture = nullptr;
}

bool Render(pl_renderer,
            const pl_frame* source,
            const pl_frame* target,
            const pl_render_params* params)
{
  ++g_renderCount;
  g_eventOrder.emplace_back("render");
  g_sourceBorrowHeld = true;
  g_lastNlq = source && source->repr.dovi && source->repr.dovi->nlq_active;
  EXPECT_NE(source, nullptr);
  EXPECT_NE(target, nullptr);
  EXPECT_NE(params, nullptr);
  EXPECT_EQ(params->num_hooks, 1U);
  EXPECT_NE(params->hooks, nullptr);
  if (params->hooks && params->num_hooks > 0 && params->hooks[0])
  {
    EXPECT_NE(params->hooks[0]->priv, nullptr);
  }
  EXPECT_NE(source->enhancement_layer, nullptr);
  EXPECT_EQ(target->planes[0].texture, &g_diagnosticTextures[g_renderCount - 1]);
  g_outputTargets[g_renderCount - 1] = target->planes[0].texture;
  return true;
}

bool Download(pl_gpu, const pl_tex_transfer_params* transfer)
{
  g_eventOrder.emplace_back("download");
  g_downloadObservedBorrow = g_downloadObservedBorrow || g_sourceBorrowHeld;
  if (!g_allowDownload)
    return false;
  const int rows = transfer->rc.y1 - transfer->rc.y0;
  const int width = transfer->rc.x1 - transfer->rc.x0;
  auto* output = static_cast<float*>(transfer->ptr);
  const float value = g_lastNlq ? 1.0F : 0.5F;
  std::fill(output, output + static_cast<std::size_t>(rows) * width * 4, value);
  return true;
}

bool Begin(void*, void** transaction)
{
  ++g_beginCount;
  g_eventOrder.emplace_back("begin");
  *transaction = reinterpret_cast<void*>(static_cast<uintptr_t>(g_beginCount));
  return true;
}

void End(void*, void*)
{
  ++g_endCount;
  g_eventOrder.emplace_back("end");
  g_sourceBorrowHeld = false;
}

void Finish()
{
  ++g_finishCount;
  g_eventOrder.emplace_back("finish");
}

void ResetMocks()
{
  g_renderCount = 0;
  g_textureCount = 0;
  g_finishCount = 0;
  g_beginCount = 0;
  g_endCount = 0;
  g_destroyRendererCount = 0;
  g_destroyTextureCount = 0;
  g_sourceBorrowHeld = false;
  g_downloadObservedBorrow = false;
  g_allowTextureCreation = true;
  g_allowDownload = true;
  g_eventOrder.clear();
  g_outputTargets = {};
  g_format = {};
  g_format.type = PL_FMT_FLOAT;
  g_format.num_components = 4;
  g_format.component_depth[0] = 32;
  g_format.component_depth[1] = 32;
  g_format.component_depth[2] = 32;
  g_format.component_depth[3] = 32;
  g_format.texel_size = 16;
  g_format.caps = static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_HOST_READABLE);
  g_format.host_bits[0] = 32;
  g_format.host_bits[1] = 32;
  g_format.host_bits[2] = 32;
  g_format.host_bits[3] = 32;
  g_format.sample_order[0] = 0;
  g_format.sample_order[1] = 1;
  g_format.sample_order[2] = 2;
  g_format.sample_order[3] = 3;
  g_targetTexture = {};
  g_targetTexture.params.format = &g_format;
  g_targetTexture.params.w = 2;
  g_targetTexture.params.h = 2;
}

LibplaceboFelQ1Api Api()
{
  return {CreateRenderer, DestroyRenderer, CreateTexture, DestroyTexture, Render, Download};
}

LibplaceboFelQ1Identity Identity()
{
  return {{3, 5, 7}, {101, 7}, {102, 7}, 3, 0, 17, 31, 37};
}
} // namespace

TEST(LibplaceboFelQ1DiagnosticTest, DisabledByDefaultAndRequiresExactPictureSelection)
{
  EXPECT_FALSE(FelQ1SelectionMatches(nullptr, {3, 5, 7}));
  EXPECT_FALSE(FelQ1SelectionMatches("3:5:6", {3, 5, 7}));
  EXPECT_FALSE(FelQ1SelectionMatches("3:5:7:8", {3, 5, 7}));
  EXPECT_FALSE(FelQ1SelectionMatches("bad", {3, 5, 7}));
  EXPECT_TRUE(FelQ1SelectionMatches("3:5:7", {3, 5, 7}));
  EXPECT_FALSE(MakeLibplaceboFelQ1Selection(nullptr, nullptr).enabled);
  EXPECT_FALSE(MakeLibplaceboFelQ1Selection("3:5:7", nullptr).enabled);
  EXPECT_FALSE(MakeLibplaceboFelQ1Selection("bad", "/tmp/fel-q1-result").enabled);
  const auto selected = MakeLibplaceboFelQ1Selection("first-qualified", "/tmp/fel-q1-result");
  EXPECT_TRUE(selected.enabled);
  EXPECT_TRUE(selected.firstQualified);
  EXPECT_EQ(selected.resultPath, "/tmp/fel-q1-result");
}

TEST(LibplaceboFelQ1DiagnosticTest, ResidualOffControlChangesOnlyNlqActivation)
{
  pl_dovi_metadata metadata{};
  metadata.nlq_active = true;
  metadata.nlq[0].offset = 0.25F;
  metadata.nonlinear.m[0][0] = 0.75F;
  pl_frame enhancement{};
  pl_frame full{};
  full.repr.dovi = &metadata;
  full.repr.sys = PL_COLOR_SYSTEM_DOLBYVISION;
  full.repr.levels = PL_COLOR_LEVELS_LIMITED;
  full.enhancement_layer = &enhancement;
  pl_dovi_metadata controlMetadata{};
  pl_frame control{};

  ASSERT_TRUE(BuildFelQ1ResidualOffControl(full, controlMetadata, control));
  EXPECT_FALSE(control.repr.dovi->nlq_active);
  EXPECT_EQ(control.enhancement_layer, full.enhancement_layer);
  EXPECT_EQ(control.repr.sys, full.repr.sys);
  EXPECT_EQ(control.repr.levels, full.repr.levels);
  EXPECT_FLOAT_EQ(control.repr.dovi->nlq[0].offset, metadata.nlq[0].offset);
  EXPECT_FLOAT_EQ(control.repr.dovi->nonlinear.m[0][0], metadata.nonlinear.m[0][0]);
  EXPECT_EQ(control.num_planes, full.num_planes);
}

TEST(LibplaceboFelQ1DiagnosticTest,
     RunsA1A2AndResidualOffOnIsolatedTargetsAndCompletesBeforeReturning)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  ResetMocks();
  auto request = FelRequest();
  pl_dovi_metadata dovi{};
  dovi.nlq_active = true;
  pl_frame enhancement{};
  pl_frame full{};
  full.repr.sys = PL_COLOR_SYSTEM_DOLBYVISION;
  full.repr.dovi = &dovi;
  full.enhancement_layer = &enhancement;
  full.num_planes = 1;
  pl_frame target{};
  target.num_planes = 1;
  target.planes[0].texture = &g_targetTexture;
  const std::vector<uint8_t> rpu = request.source.dynamicMetadata.dolbyVisionRpu.payload;
  const auto result = RunLibplaceboFelQ1(
      reinterpret_cast<pl_log>(&g_log), reinterpret_cast<pl_gpu>(&g_gpu), full, target,
      &g_format, 2, 2, request, {}, false, Identity(), rpu, {Begin, End, Finish, nullptr}, Api());

  ASSERT_EQ(result.status, LibplaceboFelQ1Status::SUCCESS);
  EXPECT_EQ(g_renderCount, 3U);
  EXPECT_EQ(g_beginCount, 3U);
  EXPECT_EQ(g_endCount, 3U);
  EXPECT_EQ(g_finishCount, 3U);
  EXPECT_EQ(g_destroyRendererCount, 3U);
  EXPECT_EQ(g_destroyTextureCount, 3U);
  EXPECT_EQ(g_outputTargets[0], &g_diagnosticTextures[0]);
  EXPECT_EQ(g_outputTargets[1], &g_diagnosticTextures[1]);
  EXPECT_EQ(g_outputTargets[2], &g_diagnosticTextures[2]);
  EXPECT_NE(g_outputTargets[0], &g_targetTexture);
  EXPECT_NE(g_outputTargets[1], &g_targetTexture);
  EXPECT_NE(g_outputTargets[2], &g_targetTexture);
  EXPECT_TRUE(result.aDeterministic);
  EXPECT_EQ(result.a1.sha256, result.a2.sha256);
  EXPECT_NE(result.a1.sha256, result.b.sha256);
  EXPECT_GT(result.a1b.differentSamples, 0U);
  EXPECT_EQ(result.a1b.sampleCount, 16U);
  EXPECT_EQ(result.a1.nonFiniteSamples, 0U);
  EXPECT_STREQ(result.conclusion, "RPU_RESIDUAL_PIXEL_EFFECT_CONFIRMED");
  ASSERT_FALSE(g_eventOrder.empty());
  EXPECT_EQ(g_eventOrder.front(), "begin");
  EXPECT_EQ(g_eventOrder.size(), 15U);
  const std::array<std::string, 5> onePass{"begin", "render", "finish", "download", "end"};
  for (std::size_t pass = 0; pass < 3; ++pass)
  {
    for (std::size_t item = 0; item < onePass.size(); ++item)
      EXPECT_EQ(g_eventOrder[pass * onePass.size() + item], onePass[item]);
  }
  EXPECT_TRUE(g_downloadObservedBorrow);
  EXPECT_FALSE(g_sourceBorrowHeld);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboFelQ1DiagnosticTest, RejectsUnqualifiedRpuAndUnreadableProductionTarget)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  ResetMocks();
  auto request = FelRequest();
  pl_dovi_metadata dovi{};
  dovi.nlq_active = true;
  pl_frame enhancement{};
  pl_frame full{};
  full.repr.dovi = &dovi;
  full.enhancement_layer = &enhancement;
  pl_frame target{};
  target.num_planes = 1;
  target.planes[0].texture = &g_targetTexture;
  auto wrongIdentity = Identity();
  wrongIdentity.picture.sequence++;
  auto result = RunLibplaceboFelQ1(reinterpret_cast<pl_log>(&g_log),
                                   reinterpret_cast<pl_gpu>(&g_gpu), full, target, &g_format,
                                   2, 2, request, {}, false, wrongIdentity,
                                   request.source.dynamicMetadata.dolbyVisionRpu.payload,
                                   {Begin, End, Finish, nullptr}, Api());
  EXPECT_EQ(result.status, LibplaceboFelQ1Status::INVALID_SOURCE);
  EXPECT_EQ(g_renderCount, 0U);

  auto badRpu = request.source.dynamicMetadata.dolbyVisionRpu.payload;
  badRpu.push_back(0x04);
  result = RunLibplaceboFelQ1(reinterpret_cast<pl_log>(&g_log),
                                   reinterpret_cast<pl_gpu>(&g_gpu), full, target, &g_format,
                                   2, 2, request, {}, false, Identity(), badRpu,
                                   {Begin, End, Finish, nullptr}, Api());
  EXPECT_EQ(result.status, LibplaceboFelQ1Status::INVALID_SOURCE);
  EXPECT_EQ(g_renderCount, 0U);

  g_format.caps = PL_FMT_CAP_RENDERABLE;
  result = RunLibplaceboFelQ1(reinterpret_cast<pl_log>(&g_log),
                              reinterpret_cast<pl_gpu>(&g_gpu), full, target, &g_format,
                              2, 2, request, {}, false, Identity(),
                              request.source.dynamicMetadata.dolbyVisionRpu.payload,
                              {Begin, End, Finish, nullptr}, Api());
  EXPECT_EQ(result.status, LibplaceboFelQ1Status::OUTPUT_FORMAT_UNAVAILABLE);
  EXPECT_EQ(g_renderCount, 0U);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}

TEST(LibplaceboFelQ1DiagnosticTest, ReportsPrivateTargetAndReadbackFailuresSeparately)
{
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
  ResetMocks();
  auto request = FelRequest();
  pl_dovi_metadata dovi{};
  dovi.nlq_active = true;
  pl_frame enhancement{};
  pl_frame full{};
  full.repr.dovi = &dovi;
  full.enhancement_layer = &enhancement;
  pl_frame target{};
  target.num_planes = 1;
  target.planes[0].texture = &g_targetTexture;
  const auto rpu = request.source.dynamicMetadata.dolbyVisionRpu.payload;

  g_allowTextureCreation = false;
  auto result = RunLibplaceboFelQ1(reinterpret_cast<pl_log>(&g_log),
                                  reinterpret_cast<pl_gpu>(&g_gpu), full, target, &g_format,
                                  2, 2, request, {}, false, Identity(), rpu,
                                  {Begin, End, Finish, nullptr}, Api());
  EXPECT_EQ(result.status, LibplaceboFelQ1Status::TARGET_CREATE_FAILED);
  EXPECT_EQ(g_renderCount, 0U);

  ResetMocks();
  g_allowDownload = false;
  result = RunLibplaceboFelQ1(reinterpret_cast<pl_log>(&g_log),
                              reinterpret_cast<pl_gpu>(&g_gpu), full, target, &g_format,
                              2, 2, request, {}, false, Identity(), rpu,
                              {Begin, End, Finish, nullptr}, Api());
  EXPECT_EQ(result.status, LibplaceboFelQ1Status::READBACK_FAILED);
  EXPECT_EQ(g_renderCount, 1U);
  EXPECT_EQ(g_finishCount, 1U);
  EXPECT_EQ(g_endCount, 1U);
#else
  GTEST_SKIP() << "pinned libplacebo lacks the FEL frame API";
#endif
}
