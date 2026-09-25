/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "OpenGLLibplaceboRenderExecution.h"
#include "utils/VulkanDiagnosticControl.h"

#include "system_gl.h"
#include "utils/log.h"

#include <cstdlib>
#include <new>
#include <string_view>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
struct OpenGLRenderTransaction
{
  GLint callerVao{};
};

bool DiagnosticGpuFinishEnabled()
{
  const char* value = std::getenv("KODI_STAGE5_DIAGNOSTIC_GL_FINISH");
  return value != nullptr && std::string_view{value} == "1";
}

bool Prepare(void*, void** transaction)
{
  auto* state = new (std::nothrow) OpenGLRenderTransaction;
  if (state == nullptr)
    return false;

  glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &state->callerVao);
  *transaction = state;
  return true;
}

bool Finalize(void*, void* transaction, bool submitted, const LibplaceboRenderExecutionRequest& request)
{
  auto* state = static_cast<OpenGLRenderTransaction*>(transaction);
  if (state == nullptr)
    return false;

  // This remains an opt-in diagnostic probe, after libplacebo accepted the
  // native issue. It is not a completion authority.
  if (submitted && DiagnosticGpuFinishEnabled())
  {
    const auto& authority = request.authority;
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STAGE5-FEL gpu-sync work={} handle={}:{} primaryIdentity={}:{}:{} "
               "targetGeneration={} enhancementAttached={} glFinishBegin=true",
               authority.work.workGeneration, authority.work.slot.index,
               authority.work.slot.generation, authority.presentationIdentity.epoch,
               authority.presentationIdentity.sequence,
               authority.presentationIdentity.timelineGeneration,
               authority.target.targetGeneration, request.sourceFrame->enhancement_layer != nullptr);
    glFinish();
    const GLenum error = glGetError();
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG, "STAGE5-FEL gpu-sync-complete work={} handle={}:{} glError={}",
               authority.work.workGeneration, authority.work.slot.index,
               authority.work.slot.generation, static_cast<unsigned int>(error));
  }

  glBindVertexArray(static_cast<GLuint>(state->callerVao));
  delete state;
  return true;
}
} // namespace

LibplaceboRenderExecutionApi CreateOpenGLLibplaceboRenderExecutionApi()
{
  return {Prepare, Finalize, nullptr};
}
} // namespace KODI::VIDEO::LIBPLACEBO
