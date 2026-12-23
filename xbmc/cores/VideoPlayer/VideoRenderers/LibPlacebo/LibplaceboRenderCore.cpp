/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboRenderCore.h"

#include "LibplaceboRenderParamsBuilder.h"

#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "rendering/vulkan/VulkanGuiLegacyAppearance.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>

#include <libplacebo/shaders/colorspace.h>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
namespace Vulkan = KODI::RENDERING::VULKAN;
// Each strip is disjoint from the video rectangle and the other strips. The
// existing output and GUI texture ownership remains with the render transaction.
// A transparent GUI pixel over black produces opaque black; premultiplied GUI
// RGB is already in the native linear SDR domain. PQ uses the same primaries,
// diffuse-white mapping and final signal-domain bound as the video rectangle.
bool RenderLinearCanvasBorders(pl_dispatch dispatch, const LibplaceboLinearCompositionRequest& input,
                               const LibplaceboPreparedRenderParams& composition)
{
  // The logical PQ domain selects the GUI mapping and signal bound; the destination transfer
  // selects the stored representation (packed ST 2084, or absolute linear FP16 for native
  // linear HDR, where 1.0 is 10000 cd/m2).
  const auto* encoded = composition.CompositionEncodedColor();
  const bool pq = encoded && encoded->transfer == PL_COLOR_TRC_PQ;
  const bool linearHdr = pq && input.destinationTransfer == PL_COLOR_TRC_LINEAR;
  const float whiteScale = composition.CompositionGuiWhiteScale();
  if ((input.destinationTransfer == PL_COLOR_TRC_PQ && !pq) ||
      (pq && whiteScale <= 0.0F))
    return false;
  const auto& rect = *input.videoRectangle;
  const int w = input.targetTexture->params.w;
  const int h = input.targetTexture->params.h;
  const int left = static_cast<int>(rect.left), top = static_cast<int>(rect.top);
  const int right = static_cast<int>(rect.right), bottom = static_cast<int>(rect.bottom);
  const std::array<pl_rect2d, 4> strips{{{0, 0, w, top}, {0, bottom, w, h},
                                       {0, top, left, bottom}, {right, top, w, bottom}}};
  const auto uvFormat = pl_find_vertex_fmt(input.gpu, PL_FMT_FLOAT, 2);
  if (!uvFormat)
    return false;
  pl_dispatch_reset_frame(dispatch);
  for (const auto& strip : strips)
  {
    if (strip.x0 == strip.x1 || strip.y0 == strip.y1)
      continue;
    const float u0 = static_cast<float>(strip.x0) / w;
    const float u1 = static_cast<float>(strip.x1) / w;
    float v0 = static_cast<float>(strip.y0) / h;
    float v1 = static_cast<float>(strip.y1) / h;
    if (input.rowOrder == LibplaceboGuiRowOrder::REVERSE_DESTINATION)
    {
      v0 = 1.0F - v0;
      v1 = 1.0F - v1;
    }
    const float uv[4][2]{{u0, v0}, {u1, v0}, {u0, v1}, {u1, v1}};
    pl_shader_va coordinates{};
    coordinates.attr.name = "kodiBorderUv";
    coordinates.attr.fmt = uvFormat;
    for (int i = 0; i < 4; ++i)
      coordinates.data[i] = uv[i];
    pl_shader_desc gui{};
    gui.desc.name = "kodiBorderGui";
    gui.desc.type = PL_DESC_SAMPLED_TEX;
    gui.binding.object = input.guiTexture;
    gui.binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    gui.binding.sample_mode = PL_TEX_SAMPLE_NEAREST;
    pl_custom_shader shader{};
    pl_shader_var white{};
    white.var = pl_var_float("kodiBorderWhiteScale");
    white.data = &whiteScale;
    white.dynamic = true;
    shader.description = "Kodi G3 linear GUI over black border";
    const std::string sample = "vec4 gui = textureLod(kodiBorderGui, kodiBorderUv, 0.0);\n";
#define KODI_BORDER_PQ_BODY \
        "vec4 gui = textureLod(kodiBorderGui, kodiBorderUv, 0.0);\n" \
        "vec3 mapped = vec3(dot(vec3(0.6274040,0.3292820,0.0433136),gui.rgb),\n" \
        "                   dot(vec3(0.0690970,0.9195400,0.0113620),gui.rgb),\n" \
        "                   dot(vec3(0.0163916,0.0880132,0.8955950),gui.rgb)) * kodiBorderWhiteScale;\n" \
        "const float kodiJoinedPqMax = 10000.0 / 203.0;\n" \
        "if (any(isnan(mapped)) || any(isinf(mapped)))\n" \
        "  mapped = vec3(kodiJoinedPqMax, 0.0, kodiJoinedPqMax);\n" \
        "else mapped = clamp(mapped, vec3(0.0), vec3(kodiJoinedPqMax));\n"
    // Native linear HDR stores the same bounded signal as absolute linear (1.0 = 10000 cd/m2).
    std::string shaderBody =
        linearHdr ? KODI_BORDER_PQ_BODY "color = vec4(mapped * (203.0 / 10000.0), 1.0);"
        : pq      ? KODI_BORDER_PQ_BODY "color = vec4(mapped, 1.0);"
                  : "vec4 gui = textureLod(kodiBorderGui, kodiBorderUv, 0.0);\n"
                    "color = vec4(gui.rgb, 1.0);";
#undef KODI_BORDER_PQ_BODY
    const bool legacyAppearance = input.destinationTransfer == PL_COLOR_TRC_LINEAR &&
                                  Vulkan::GetVulkanGuiLegacyAppearance();
    if (legacyAppearance)
    {
      if (shaderBody.compare(0, sample.size(), sample) != 0)
        return false;
      const std::string transform =
          "if (!(gui.a > 0.0) || gui.a > 1.0)\n"
          "  gui = vec4(0.0);\n"
          "else\n"
          "{\n"
          "  float kodiAlpha = gui.a;\n"
          "  vec3 kodiStraight = gui.rgb / kodiAlpha;\n"
          "  vec3 kodiLinear = clamp(kodiStraight, vec3(0.0), vec3(1.0));\n"
          "  vec3 kodiEncoded = clamp(pow(kodiLinear / vec3(0.870310545), vec3(1.0 / 2.4)) - "
          "vec3(0.0595848374), vec3(0.0), vec3(1.0));\n"
          "  vec3 kodiTransformed = pow(kodiEncoded, vec3(2.2));\n"
          "  kodiTransformed = mix(kodiTransformed, vec3(1.0), step(vec3(1.0), kodiStraight));\n"
          "  gui.rgb = kodiTransformed * kodiAlpha;\n"
          "}\n";
      shaderBody.insert(sample.size(), transform);
      shader.description = "Kodi G3 legacy appearance GUI over black border";
    }
    shader.body = shaderBody.c_str();
    if (pq)
    {
      shader.variables = &white;
      shader.num_variables = 1;
    }
    shader.input = PL_SHADER_SIG_NONE;
    shader.output = PL_SHADER_SIG_COLOR;
    shader.descriptors = &gui;
    shader.num_descriptors = 1;
    shader.vertex_attribs = &coordinates;
    shader.num_vertex_attribs = 1;
    shader.output_w = strip.x1 - strip.x0;
    shader.output_h = strip.y1 - strip.y0;
    auto sh = pl_dispatch_begin(dispatch);
    if (!sh)
      return false;
    if (!pl_shader_custom(sh, &shader))
    {
      pl_dispatch_abort(dispatch, &sh);
      return false;
    }
    if (pq && !linearHdr)
      pl_shader_delinearize(sh, encoded);
    struct pl_dispatch_params params{};
    params.shader = &sh;
    params.target = input.targetTexture;
    params.rect = strip;
    if (!pl_dispatch_finish(dispatch, &params))
      return false;
    if (legacyAppearance)
      Vulkan::LogVulkanGuiLegacyAppearanceActivation(
          Vulkan::VulkanGuiLegacyAppearanceRoute::JOINED_BORDER);
  }
  return true;
}

bool PeakDetectionDiagnosticsEnabled()
{
  static const bool enabled = std::getenv("KODI_STAGE5_DIAGNOSTIC_PEAK_DETECTION") != nullptr;
  return enabled;
}

const KODI::VIDEO::VideoColorRenderRequest* QualifiedColorRequest(
    const LibplaceboRenderExecutionRequest& request)
{
  if (request.authority.qualifiedExecution != nullptr)
    return request.authority.qualifiedExecution->ProcessRequest();
  return request.authority.qualifiedColor;
}

bool SamePeakSource(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.timelineGeneration == right.timelineGeneration;
}

const char* PeakDetectionModeName(KODI::VIDEO::VideoPeakDetectionMode mode)
{
  switch (mode)
  {
    case KODI::VIDEO::VideoPeakDetectionMode::DISABLED:
      return "DISABLED";
    case KODI::VIDEO::VideoPeakDetectionMode::ENABLED:
      return "ENABLED";
  }
  return "INVALID";
}

} // namespace

CLibplaceboRenderCore::CLibplaceboRenderCore(LibplaceboRendererApi rendererApi,
                                             LibplaceboRenderExecutionApi executionApi)
  : m_rendererApi(rendererApi), m_executionApi(executionApi)
{
}

CLibplaceboRenderCore::~CLibplaceboRenderCore()
{
  Shutdown();
}

bool CLibplaceboRenderCore::Initialize(const LibplaceboBackendSnapshot& snapshot)
{
  if (m_renderer != nullptr)
    return IsExactFor(snapshot);

  if (!snapshot.IsReady() || m_rendererApi.create == nullptr || m_rendererApi.destroy == nullptr)
    return false;

  const pl_renderer renderer = m_rendererApi.create(snapshot.log, snapshot.gpu);
  if (renderer == nullptr)
    return false;

  m_renderer = renderer;
  m_log = snapshot.log;
  m_gpu = snapshot.gpu;
  m_executionContext = snapshot.executionContext;
  m_executionDomain = snapshot.executionDomain;
  return true;
}

bool CLibplaceboRenderCore::IsExactFor(const LibplaceboBackendSnapshot& snapshot) const
{
  return m_renderer != nullptr && snapshot.IsReady() && snapshot.log == m_log &&
         snapshot.gpu == m_gpu && snapshot.executionContext == m_executionContext &&
         snapshot.executionDomain == m_executionDomain;
}

void CLibplaceboRenderCore::SetExecutionApi(LibplaceboRenderExecutionApi executionApi)
{
  std::lock_guard<std::mutex> lock(m_renderMutex);
  m_executionApi = executionApi;
}

void CLibplaceboRenderCore::ResetTemporalStateLocked()
{
  if (m_renderer != nullptr && m_rendererApi.flushCache != nullptr)
    m_rendererApi.flushCache(m_renderer);

  m_peakDetectionEnabled.reset();
  m_peakDetectionSource.reset();
  m_peakDetectionSettingsGeneration = 0;
}

void CLibplaceboRenderCore::ResetTemporalState()
{
  std::lock_guard<std::mutex> lock(m_renderMutex);
  ResetTemporalStateLocked();
  m_lastPresentationSource.reset();
}

void CLibplaceboRenderCore::PreparePeakDetectionStateLocked(
    const LibplaceboRenderExecutionRequest& request)
{
  const bool peakDetectionEnabled = request.renderParams->peak_detect_params != nullptr;
  const auto* color = QualifiedColorRequest(request);
  const uint64_t settingsGeneration = color ? color->settingsGeneration : 0;

  // A persistent renderer may retain libplacebo frame-mixing history. Never
  // carry that history across an authoritative epoch/timeline boundary.
  if (m_lastPresentationSource &&
      !SamePeakSource(*m_lastPresentationSource, request.authority.presentationIdentity))
    ResetTemporalStateLocked();
  m_lastPresentationSource = request.authority.presentationIdentity;

  bool resetRequired = false;
  if (m_peakDetectionEnabled)
  {
    resetRequired = *m_peakDetectionEnabled != peakDetectionEnabled;
    if (peakDetectionEnabled && m_peakDetectionSource)
    {
      resetRequired = resetRequired ||
                      !SamePeakSource(*m_peakDetectionSource,
                                      request.authority.presentationIdentity) ||
                      (settingsGeneration != 0 && m_peakDetectionSettingsGeneration != 0 &&
                       settingsGeneration != m_peakDetectionSettingsGeneration);
    }
  }

  if (resetRequired)
    ResetTemporalStateLocked();

  m_peakDetectionEnabled = peakDetectionEnabled;
  m_peakDetectionSource = peakDetectionEnabled
                              ? std::optional{request.authority.presentationIdentity}
                              : std::nullopt;
  m_peakDetectionSettingsGeneration = settingsGeneration;

  if (PeakDetectionDiagnosticsEnabled() && color != nullptr)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "PLAYBACK-COLOR-PEAK render work={} identity={}:{}:{} source={} processing={} "
        "peakMode={} peakQualified={} peakParamsPresent={} dynamicMetadata={} doviReshape={} "
        "output={} settingsGeneration={} temporalReset={}",
        request.authority.work.workGeneration, request.authority.presentationIdentity.epoch,
        request.authority.presentationIdentity.sequence,
        request.authority.presentationIdentity.timelineGeneration,
        KODI::VIDEO::ToString(color->source.classification),
        static_cast<int>(color->processing.path),
        PeakDetectionModeName(color->processing.colorMap.peakDetection),
        KODI::VIDEO::IsVideoColorPeakDetectionQualified(*color), peakDetectionEnabled,
        static_cast<int>(color->processing.dynamicMetadata),
        static_cast<int>(color->processing.dolbyVisionReshape),
        static_cast<int>(color->desiredOutput.encoding), settingsGeneration, resetRequired);
  }
}

LibplaceboRenderResult CLibplaceboRenderCore::ExecuteRenderRequest(
    const LibplaceboRenderRequest& request) const
{
  if (!request.IsStructurallyValid())
    return {request.work, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt, std::nullopt};
  if (m_renderer == nullptr)
    return {request.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt, std::nullopt};
  if (request.target.executionContext != m_executionContext)
    return {request.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt, std::nullopt};
  if (request.executionDomain != m_executionDomain)
    return {request.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt, std::nullopt};

  // Rendering is intentionally deferred. Returning UNSUPPORTED is the
  // fail-closed S02.1A result and carries no fabricated completion evidence.
  return {request.work, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt, std::nullopt};
}

LibplaceboRenderResult CLibplaceboRenderCore::ExecuteRenderRequest(
    const LibplaceboRenderExecutionRequest& request)
{
  const auto& authority = request.authority;
  if (!request.IsStructurallyValid())
  {
    const bool dovi = request.sourceFrame && request.sourceFrame->repr.dovi != nullptr;
    const bool nlq = dovi && request.sourceFrame->repr.dovi->nlq_active;
    const bool enhancement = request.sourceFrame && request.sourceFrame->enhancement_layer != nullptr;
    if (dovi || enhancement)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL render-core rejected predicate=EXECUTION_REQUEST_STRUCTURAL_VALIDITY "
          "work={} authorityValid={} sourcePresent={} targetPresent={} paramsPresent={} "
          "leaseAccepted={} dovi={} nlq={} enhancement={}",
          authority.work.workGeneration, authority.IsStructurallyValid(),
          request.sourceFrame != nullptr, request.targetFrame != nullptr,
          request.renderParams != nullptr, request.executionLease.IsAccepted(), dovi, nlq,
          enhancement);
    }
    return {authority.work, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt, std::nullopt};
  }
  if (m_renderer == nullptr || m_rendererApi.render == nullptr)
    return {authority.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt, std::nullopt};
  if (authority.target.executionContext != m_executionContext ||
      authority.executionDomain != m_executionDomain ||
      request.executionLease.executionContext != m_executionContext ||
      request.executionLease.executionDomain != m_executionDomain)
    return {authority.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt, std::nullopt};

  auto flightIdentity = m_flightVideoIdentity;
  if (flightIdentity)
    flightIdentity->workGeneration = authority.work.workGeneration;

  // libplacebo declares pl_renderer unsafe for concurrent use. Measure the
  // exact mutex wait separately from the serialized render work.
  KODI::UTILS::FlightVideoSpan renderMutexWaitSpan{
      KODI::UTILS::FlightVideoStage::RENDER_MUTEX_WAIT, flightIdentity};
  std::unique_lock<std::mutex> lock(m_renderMutex, std::defer_lock);
  lock.lock();
  renderMutexWaitSpan.SetResult(1);
  renderMutexWaitSpan.Finish();

  const auto* composition = request.compositionParams;
  const bool hasCompositionHook =
      CLibplaceboRenderParamsBuilder::HasLinearCompositionHook(*request.renderParams);
  if (composition || hasCompositionHook)
  {
    const auto* input = composition ? composition->CompositionInput() : nullptr;
    if (!input || !hasCompositionHook || &composition->Params() != request.renderParams ||
        composition->LinearCompositionHookStatus() != LibplaceboCompositionHookStatus::NOT_INVOKED ||
        input->gpu != m_gpu || request.targetFrame->num_planes != 1 ||
        request.targetFrame->planes[0].texture != input->targetTexture ||
        request.targetFrame->color.transfer != PL_COLOR_TRC_LINEAR ||
        !m_executionApi.prepare || !m_executionApi.finalize ||
        !m_executionApi.validateComposition ||
        (m_executionApi.validateCompositionTarget &&
         !m_executionApi.validateCompositionTarget(m_executionApi.context, authority.target)) ||
        !m_executionApi.validateComposition(m_executionApi.context, input->guiTexture,
                                             input->targetTexture))
    {
      LibplaceboRenderResult result{authority.work, LibplaceboOperationStatus::INVALID_REQUEST,
                                    std::nullopt};
      result.rejectionPredicate = "COMPOSITION_EXECUTION_NOT_EXACT";
      return result;
    }
  }

  // pl_renderer owns the temporal peak-detection shader state. The policy
  // request remains the sole authority for enabling it; this core only resets
  // already-authorized state when exact source/settings lifetime changes.
  KODI::UTILS::FlightVideoSpan peakStateSpan{
      KODI::UTILS::FlightVideoStage::RENDER_PEAK_STATE_PREPARE, flightIdentity};
  PreparePeakDetectionStateLocked(request);
  peakStateSpan.SetResult(1);
  peakStateSpan.Finish();


  void* executionTransaction{};
  LibplaceboPostRenderReceipt postRenderReceipt{};
  bool executionPrepared{false};
  if (m_executionApi.prepare != nullptr || m_executionApi.finalize != nullptr)
  {
    KODI::UTILS::FlightVideoSpan executionPrepareSpan{
        KODI::UTILS::FlightVideoStage::LIBPLACEBO_EXECUTION_PREPARE, flightIdentity};
    if (m_executionApi.prepare == nullptr || m_executionApi.finalize == nullptr ||
        !m_executionApi.prepare(m_executionApi.context, &executionTransaction))
      return {authority.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt, std::nullopt};
    executionPrepareSpan.SetResult(1);
    executionPrepareSpan.Finish();
    executionPrepared = true;
  }

  const pl_render_params* renderParams = request.renderParams;

  if (!authority.importedResources.empty() && request.sourceFrame != nullptr &&
      authority.importedResources.front()->importer == LibplaceboFrameImporterKind::VULKAN_FRAME)
  {
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGINFO,
        "VULKAN-DECODE-SOURCE-FRAME importer=VULKAN_FRAME mappedFrame=true acquire={} release={} "
        "planeCount={}",
        request.sourceFrame->acquire ? "present" : "absent",
        request.sourceFrame->release ? "present" : "absent", request.sourceFrame->num_planes);
  }

  KODI::UTILS::FlightVideoSpan renderImageSpan{
      KODI::UTILS::FlightVideoStage::PL_RENDER_IMAGE, flightIdentity};
  // Observe the actual frame handed to libplacebo, not source side-data or
  // a policy intention. A later failed render/finalize must not expose this
  // as successful execution evidence.
  const bool doviInputAttached = request.sourceFrame->repr.dovi != nullptr;
  // The full-canvas path stays exactly as before. For a partial canvas the
  // crop describes the video destination only; borders are explicitly written
  // after the render, before either external ownership return is submitted.
  const auto* compositionInput = composition ? composition->CompositionInput() : nullptr;
  const bool partialCanvas = compositionInput && compositionInput->videoRectangle;
  pl_frame partialTarget{};
  pl_render_params partialParams{};
  const pl_frame* renderTarget = request.targetFrame;
  if (partialCanvas)
  {
    const auto& rect = *compositionInput->videoRectangle;
    partialTarget = *request.targetFrame;
    partialTarget.crop = {static_cast<float>(rect.left), static_cast<float>(rect.top),
                          static_cast<float>(rect.right), static_cast<float>(rect.bottom)};
    renderTarget = &partialTarget;
    partialParams = *renderParams;
    partialParams.border = PL_CLEAR_SKIP;
    renderParams = &partialParams;
  }
  bool submitted = m_rendererApi.render(m_renderer, request.sourceFrame, renderTarget, renderParams);
  if (submitted && partialCanvas)
  {
    if (!m_borderDispatch)
      m_borderDispatch = pl_dispatch_create(m_log, m_gpu);
    submitted = composition->LinearCompositionHookStatus() == LibplaceboCompositionHookStatus::APPLIED &&
                m_borderDispatch && RenderLinearCanvasBorders(m_borderDispatch, *compositionInput,
                                                               *composition);
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO,
        "VULKAN-G3-BORDERS result={} videoRect={},{},{},{} canvas={}x{}",
        submitted ? "COMPLETE" : "FAILED", compositionInput->videoRectangle->left,
        compositionInput->videoRectangle->top, compositionInput->videoRectangle->right,
        compositionInput->videoRectangle->bottom, compositionInput->targetTexture->params.w,
        compositionInput->targetTexture->params.h);
  }
  renderImageSpan.SetResult(submitted ? 1 : 0);
  renderImageSpan.Finish();

  auto executionRequest = request;
  executionRequest.postRenderReceipt = &postRenderReceipt;
  KODI::UTILS::FlightVideoSpan executionFinalizeSpan{
      KODI::UTILS::FlightVideoStage::LIBPLACEBO_EXECUTION_FINALIZE, flightIdentity};
  const bool executionFinalized =
      !executionPrepared || m_executionApi.finalize(m_executionApi.context, executionTransaction,
                                                    submitted, executionRequest);
  executionFinalizeSpan.SetResult(executionFinalized ? 1 : 0);
  executionFinalizeSpan.Finish();


  const RendererCompletionToken pending{m_executionContext, authority.work,
                                        RendererCompletionState::PENDING};
  // A successful return only proves submission. A false return can follow GPU
  // activity, so both paths retain exact PENDING containment ownership.
  LibplaceboRenderResult result{
      authority.work,
      submitted && executionFinalized ? LibplaceboOperationStatus::SUCCESS
                                      : LibplaceboOperationStatus::BACKEND_ERROR,
      pending,
      postRenderReceipt.IsValid() ? std::optional{postRenderReceipt} : std::nullopt};
  // A successful libplacebo return can omit or disable a hook. Finalize first:
  // the GPU may have issued work and both native ownership returns must be retained.
  if (composition && result.status == LibplaceboOperationStatus::SUCCESS &&
      composition->LinearCompositionHookStatus() != LibplaceboCompositionHookStatus::APPLIED)
  {
    result.status = LibplaceboOperationStatus::BACKEND_ERROR;
    result.rejectionPredicate = "COMPOSITION_HOOK_NOT_APPLIED";
  }
  if (result.status == LibplaceboOperationStatus::SUCCESS)
  {
    result.renderedProduct = composition ? LibplaceboRenderedProduct::VIDEO_GUI_COMPOSITED
                                         : LibplaceboRenderedProduct::VIDEO_ONLY;
    // The PQ composition hook bounds the final blend; all requested border
    // strips have also completed submission through the same bounded shader.
    // Both physical storages of the logical PQ output apply the same post-blend bound.
    result.joinedPqDomainBounded = compositionInput && composition &&
        composition->CompositionEncodedColor() &&
        composition->CompositionEncodedColor()->transfer == PL_COLOR_TRC_PQ &&
        (compositionInput->destinationTransfer == PL_COLOR_TRC_PQ ||
         compositionInput->destinationTransfer == PL_COLOR_TRC_LINEAR);
    result.dolbyVisionInput = doviInputAttached ? LibplaceboDolbyVisionInputEvidence::ATTACHED
                                              : LibplaceboDolbyVisionInputEvidence::ABSENT;
  }
  return result;
}

void CLibplaceboRenderCore::Shutdown()
{
  if (m_renderer == nullptr)
    return;

  pl_dispatch_destroy(&m_borderDispatch);
  pl_renderer renderer = std::exchange(m_renderer, nullptr);
  m_log = nullptr;
  m_gpu = nullptr;
  m_executionContext = {};
  m_executionDomain = {};
  m_peakDetectionEnabled.reset();
  m_peakDetectionSource.reset();
  m_lastPresentationSource.reset();
  m_peakDetectionSettingsGeneration = 0;
  KODI::UTILS::FlightVideoSpan destroySpan{
      KODI::UTILS::FlightVideoStage::LIBPLACEBO_RENDERER_DESTROY, m_flightVideoIdentity};
  m_rendererApi.destroy(&renderer);
  destroySpan.SetResult(1);
  destroySpan.Finish();
}

} // namespace KODI::VIDEO::LIBPLACEBO
