/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboRenderCore.h"

#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "system_gl.h"
#include "utils/log.h"

#include <array>
#include <cstdint>
#include <cstdlib>
#include <string_view>
#include <utility>

#include <libplacebo/opengl.h>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
struct RenderPassObservation
{
  unsigned int framePasses{};
  unsigned int blendPasses{};
};

void ObserveRenderPass(void* priv, const struct pl_render_info* info)
{
  if (priv == nullptr || info == nullptr)
    return;

  auto& observation = *static_cast<RenderPassObservation*>(priv);
  switch (info->stage)
  {
    case PL_RENDER_STAGE_FRAME:
      ++observation.framePasses;
      break;
    case PL_RENDER_STAGE_BLEND:
      ++observation.blendPasses;
      break;
    default:
      break;
  }
}

/*! \brief Explicitly opt-in diagnostic only; never a completion authority. */
bool Stage5DiagnosticGpuFinishEnabled()
{
  const char* value = std::getenv("KODI_STAGE5_DIAGNOSTIC_GL_FINISH");
  return value != nullptr && std::string_view{value} == "1";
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

CLibplaceboRenderCore::CLibplaceboRenderCore(LibplaceboRendererApi rendererApi)
  : m_rendererApi(rendererApi)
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
}

void CLibplaceboRenderCore::PreparePeakDetectionStateLocked(
    const LibplaceboRenderExecutionRequest& request)
{
  const bool peakDetectionEnabled = request.renderParams->peak_detect_params != nullptr;
  const auto* color = QualifiedColorRequest(request);
  const uint64_t settingsGeneration = color ? color->settingsGeneration : 0;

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
    CLog::LogF(
        LOGDEBUG,
        "STAGE5-COLOR-PEAK render work={} identity={}:{}:{} source={} processing={} "
        "peakMode={} peakQualified={} peakParamsPresent={} dynamicMetadata={} doviReshape={} "
        "output={} settingsGeneration={} temporalReset={}",
        request.authority.work.workGeneration, request.authority.presentationIdentity.epoch,
        request.authority.presentationIdentity.sequence,
        request.authority.presentationIdentity.timelineGeneration,
        KODI::VIDEO::ToString(color->source.classification), static_cast<int>(color->processing.path),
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
    return {request.work, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
  if (m_renderer == nullptr)
    return {request.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
  if (request.target.executionContext != m_executionContext)
    return {request.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};
  if (request.executionDomain != m_executionDomain)
    return {request.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};

  // Rendering is intentionally deferred. Returning UNSUPPORTED is the
  // fail-closed S02.1A result and carries no fabricated completion evidence.
  return {request.work, LibplaceboOperationStatus::UNSUPPORTED, std::nullopt};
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
      CLog::LogF(LOGERROR,
                 "STAGE5-FEL render-core rejected predicate=EXECUTION_REQUEST_STRUCTURAL_VALIDITY "
                 "work={} authorityValid={} sourcePresent={} targetPresent={} paramsPresent={} "
                 "leaseAccepted={} dovi={} nlq={} enhancement={}",
                 authority.work.workGeneration, authority.IsStructurallyValid(),
                 request.sourceFrame != nullptr, request.targetFrame != nullptr,
                 request.renderParams != nullptr, request.executionLease.IsAccepted(), dovi, nlq,
                 enhancement);
    }
    return {authority.work, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt};
  }
  if (m_renderer == nullptr || m_rendererApi.render == nullptr)
    return {authority.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt};
  if (authority.target.executionContext != m_executionContext ||
      authority.executionDomain != m_executionDomain ||
      request.executionLease.executionContext != m_executionContext ||
      request.executionLease.executionDomain != m_executionDomain)
    return {authority.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt};

  // libplacebo declares pl_renderer unsafe for concurrent use. The qualified
  // params and both descriptions are call-scoped and may disappear on return.
  std::lock_guard<std::mutex> lock(m_renderMutex);

  // pl_renderer owns the temporal peak-detection shader state. The policy
  // request remains the sole authority for enabling it; this core only resets
  // already-authorized state when exact source/settings lifetime changes.
  PreparePeakDetectionStateLocked(request);


  // libplacebo owns its internal OpenGL state while rendering, but Kodi owns the
  // surrounding context state. Preserve the caller's VAO across this foreign
  // renderer boundary so standalone video cannot invalidate subsequent GUI draws.
  GLint callerVao = 0;
  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &callerVao);

  RenderPassObservation passObservation;
  pl_render_params observedParams{};
  const pl_render_params* renderParams = request.renderParams;

  static uint64_t lastObservedSourceWorkGeneration{};
  const bool fel = request.sourceFrame->repr.dovi != nullptr &&
                   request.sourceFrame->enhancement_layer != nullptr;
  const bool doviMel = request.sourceFrame->repr.dovi != nullptr &&
                       !request.sourceFrame->repr.dovi->nlq_active &&
                       request.sourceFrame->enhancement_layer == nullptr;
  if (fel)
  {
    CLog::LogF(LOGDEBUG,
               "STAGE5-FEL pl_render_image issue begin work={} dovi={} nlq={} enhancement={} "
               "primaryPlanes={} enhancementPlanes={} targetPlanes={}",
               authority.work.workGeneration, true, request.sourceFrame->repr.dovi->nlq_active, true,
               request.sourceFrame->num_planes, request.sourceFrame->enhancement_layer->num_planes,
               request.targetFrame->num_planes);
  }
  else if (doviMel)
  {
    CLog::LogF(LOGDEBUG,
               "STAGE5-DOVI pl_render_image issue begin work={} dovi={} nlqActive={} enhancement={} "
               "primaryPlanes={} targetPlanes={} authorityValid={}",
               authority.work.workGeneration, true, false, false, request.sourceFrame->num_planes,
               request.targetFrame->num_planes, authority.IsStructurallyValid());
  }
  const bool submitted =
      m_rendererApi.render(m_renderer, request.sourceFrame, request.targetFrame, renderParams);
  if (fel)
  {
    CLog::LogF(LOGDEBUG, "STAGE5-FEL pl_render_image issue result work={} success={}",
               authority.work.workGeneration, submitted);
  }
  else if (doviMel)
  {
    CLog::LogF(LOGDEBUG, "STAGE5-DOVI pl_render_image issue result work={} success={}",
               authority.work.workGeneration, submitted);
  }

  // This is an intentionally disruptive runtime probe, not a replacement for
  // the exact fence-based completion provider. It is disabled unless the
  // diagnostic environment requests it and runs only after libplacebo has
  // accepted the native issue. Keeping the normal completion path intact lets
  // a playback comparison distinguish an in-flight GPU lifetime problem from
  // incorrect source/target content submitted before GPU execution.
  if (submitted && Stage5DiagnosticGpuFinishEnabled())
  {
    CLog::LogF(LOGDEBUG,
               "STAGE5-FEL gpu-sync work={} handle={}:{} primaryIdentity={}:{}:{} "
               "targetGeneration={} enhancementAttached={} glFinishBegin=true",
               authority.work.workGeneration, authority.work.slot.index, authority.work.slot.generation,
               authority.presentationIdentity.epoch, authority.presentationIdentity.sequence,
               authority.presentationIdentity.timelineGeneration, authority.target.targetGeneration,
               request.sourceFrame->enhancement_layer != nullptr);
    glFinish();
    const GLenum error = glGetError();
    CLog::LogF(LOGDEBUG,
               "STAGE5-FEL gpu-sync-complete work={} handle={}:{} glError={}",
               authority.work.workGeneration, authority.work.slot.index, authority.work.slot.generation,
               static_cast<unsigned int>(error));
  }




  glBindVertexArray(static_cast<GLuint>(callerVao));


  const RendererCompletionToken pending{m_executionContext, authority.work,
                                        RendererCompletionState::PENDING};
  // A successful return only proves submission. A false return can follow GPU
  // activity, so both paths retain exact PENDING containment ownership.
  return {authority.work,
          submitted ? LibplaceboOperationStatus::SUCCESS : LibplaceboOperationStatus::BACKEND_ERROR,
          pending};
}

void CLibplaceboRenderCore::Shutdown()
{
  if (m_renderer == nullptr)
    return;

  pl_renderer renderer = std::exchange(m_renderer, nullptr);
  m_log = nullptr;
  m_gpu = nullptr;
  m_executionContext = {};
  m_executionDomain = {};
  m_peakDetectionEnabled.reset();
  m_peakDetectionSource.reset();
  m_peakDetectionSettingsGeneration = 0;
  m_rendererApi.destroy(&renderer);
}

} // namespace KODI::VIDEO::LIBPLACEBO
