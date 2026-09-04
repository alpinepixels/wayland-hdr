/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "OpenGLLibplaceboPresenter.h"

#include "LibplaceboGpuStageFences.h"
#include "StandaloneVideoRenderExtent.h"

#include "../PresentationCadenceTrace.h"
#include "system_gl.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
LibplaceboOperationStatus ToStatus(RendererCompletionProviderStatus status)
{
  switch (status)
  {
    case RendererCompletionProviderStatus::RETRY_LATER:
      return LibplaceboOperationStatus::RETRY_LATER;
    case RendererCompletionProviderStatus::STALE_CONTEXT:
    case RendererCompletionProviderStatus::STALE_DOMAIN:
      return LibplaceboOperationStatus::STALE_CONTEXT;
    case RendererCompletionProviderStatus::BACKEND_LOST:
      return LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST;
    default:
      return LibplaceboOperationStatus::BACKEND_ERROR;
  }
}

void LogCadencePresenterNoDraw(const LibplaceboPresentationRequest& request,
                               KODI::VIDEO::PresentationCadenceNoDrawReason reason)
{
  if (!KODI::VIDEO::CPresentationCadenceTrace::IsEnabled())
    return;

  KODI::VIDEO::CPresentationCadenceTrace::RecordNoDraw(reason);
  const auto serials = KODI::VIDEO::CPresentationCadenceTrace::CurrentSerials();
  CLog::LogF(LOGDEBUG,
             "STAGE5-CADENCE video-no-draw loop={} swap={} current={} past={} work={} "
             "identity={}:{}:{} reason={}",
             serials.renderLoopSerial, serials.swapSerial,
             request.work.resource.primaryHandle ? request.work.resource.primaryHandle->ToString()
                                                 : "none",
             request.diagnosticPastHandle.ToString(), request.work.workGeneration,
             request.presentation.epoch, request.presentation.sequence,
             request.presentation.timelineGeneration,
             KODI::VIDEO::PresentationCadenceNoDrawReasonName(reason));
}

class COpenGLPresenterStateGuard
{
public:
  COpenGLPresenterStateGuard()
  {
    glGetIntegerv(GL_CURRENT_PROGRAM, &m_program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_arrayBuffer);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &m_elementBuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_readFramebuffer);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_drawFramebuffer);
    glGetIntegerv(GL_VIEWPORT, m_viewport.data());
    glGetIntegerv(GL_SCISSOR_BOX, m_scissorBox.data());
    glGetIntegerv(GL_ACTIVE_TEXTURE, &m_activeTexture);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_textureUnit0);
    glGetIntegerv(GL_SAMPLER_BINDING, &m_samplerUnit0);
    glActiveTexture(m_activeTexture);
    glGetIntegerv(GL_BLEND_SRC_RGB, &m_blendSrcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &m_blendDstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &m_blendSrcAlpha);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &m_blendDstAlpha);
    glGetIntegerv(GL_BLEND_EQUATION_RGB, &m_blendEquationRgb);
    glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &m_blendEquationAlpha);
    glGetBooleanv(GL_COLOR_WRITEMASK, m_colorMask.data());
    glGetBooleanv(GL_DEPTH_WRITEMASK, &m_depthMask);
    glGetIntegerv(GL_DEPTH_FUNC, &m_depthFunc);
    m_scissor = glIsEnabled(GL_SCISSOR_TEST);
    m_blend = glIsEnabled(GL_BLEND);
    m_depth = glIsEnabled(GL_DEPTH_TEST);
    m_cull = glIsEnabled(GL_CULL_FACE);
    m_framebufferSrgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
  }
  ~COpenGLPresenterStateGuard()
  {
    glUseProgram(m_program);
    glBindVertexArray(m_vao);
    glBindBuffer(GL_ARRAY_BUFFER, m_arrayBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_elementBuffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_readFramebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_drawFramebuffer);
    glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
    glScissor(m_scissorBox[0], m_scissorBox[1], m_scissorBox[2], m_scissorBox[3]);
    SetEnabled(GL_SCISSOR_TEST, m_scissor);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, m_textureUnit0);
    glBindSampler(0, static_cast<GLuint>(m_samplerUnit0));
    glActiveTexture(m_activeTexture);
    glBlendFuncSeparate(m_blendSrcRgb, m_blendDstRgb, m_blendSrcAlpha, m_blendDstAlpha);
    glBlendEquationSeparate(m_blendEquationRgb, m_blendEquationAlpha);
    SetEnabled(GL_BLEND, m_blend);
    glColorMask(m_colorMask[0], m_colorMask[1], m_colorMask[2], m_colorMask[3]);
    glDepthMask(m_depthMask);
    glDepthFunc(m_depthFunc);
    SetEnabled(GL_DEPTH_TEST, m_depth);
    SetEnabled(GL_CULL_FACE, m_cull);
    SetEnabled(GL_FRAMEBUFFER_SRGB, m_framebufferSrgb);
  }

private:
  static void SetEnabled(GLenum capability, GLboolean enabled)
  {
    if (enabled)
      glEnable(capability);
    else
      glDisable(capability);
  }
  GLint m_program{}, m_vao{}, m_arrayBuffer{}, m_elementBuffer{}, m_readFramebuffer{},
      m_drawFramebuffer{}, m_activeTexture{}, m_textureUnit0{}, m_samplerUnit0{}, m_blendSrcRgb{},
      m_blendDstRgb{}, m_blendSrcAlpha{}, m_blendDstAlpha{}, m_blendEquationRgb{},
      m_blendEquationAlpha{}, m_depthFunc{};
  std::array<GLint, 4> m_viewport{}, m_scissorBox{};
  std::array<GLboolean, 4> m_colorMask{};
  GLboolean m_depthMask{};
  GLboolean m_scissor{}, m_blend{}, m_depth{}, m_cull{}, m_framebufferSrgb{};
};

void DrawUncoveredPresentationRegions(const LibplaceboPresentationLayoutSnapshot& layout,
                                      GLuint uncoveredProgram)
{
  const int width = layout.backbufferPixelWidth;
  const int height = layout.backbufferPixelHeight;
  if (width <= 0 || height <= 0)
    return;

  float minX = layout.destination[0].x;
  float maxX = layout.destination[0].x;
  float minY = layout.destination[0].y;
  float maxY = layout.destination[0].y;
  for (std::size_t i = 1; i < layout.destination.size(); ++i)
  {
    minX = std::min(minX, layout.destination[i].x);
    maxX = std::max(maxX, layout.destination[i].x);
    minY = std::min(minY, layout.destination[i].y);
    maxY = std::max(maxY, layout.destination[i].y);
  }

  // Draw through the fractional video edge. The subsequent video draw
  // overwrites any sub-pixel overlap, while no stale GUI pixel can survive
  // immediately outside the destination quad.
  const int left = std::clamp(static_cast<int>(std::ceil(minX)), 0, width);
  const int right = std::clamp(static_cast<int>(std::floor(maxX)), 0, width);
  const int topEdge = std::clamp(static_cast<int>(std::ceil(minY)), 0, height);
  const int bottomEdge = std::clamp(static_cast<int>(std::floor(maxY)), 0, height);

  glViewport(0, 0, width, height);
  glEnable(GL_SCISSOR_TEST);
  glUseProgram(uncoveredProgram);

  const auto draw = [](int x, int y, int w, int h)
  {
    if (w <= 0 || h <= 0)
      return;
    glScissor(x, y, w, h);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  };

  draw(0, 0, left, height);
  draw(right, 0, width - right, height);

  const int interiorWidth = std::max(0, right - left);
  draw(left, height - topEdge, interiorWidth, topEdge);
  draw(left, 0, interiorWidth, height - bottomEdge);

  glDisable(GL_SCISSOR_TEST);
}

struct PresenterDestinationViewport
{
  GLint x{};
  GLint y{};
  GLsizei width{};
  GLsizei height{};
};

std::optional<PresenterDestinationViewport> ResolvePresenterDestinationViewport(
    const LibplaceboPresentationLayoutSnapshot& layout)
{
  const CRect destination{layout.destination[0].x, layout.destination[0].y,
                          layout.destination[2].x, layout.destination[2].y};
  const auto extent = ResolveStandaloneVideoRenderExtent(destination);
  if (!extent || extent->width > static_cast<uint32_t>(std::numeric_limits<GLsizei>::max()) ||
      extent->height > static_cast<uint32_t>(std::numeric_limits<GLsizei>::max()))
  {
    return std::nullopt;
  }

  const auto roundedCoordinate = [](float coordinate) -> std::optional<int64_t>
  {
    const double rounded = std::round(static_cast<double>(coordinate));
    if (!std::isfinite(rounded) ||
        rounded < static_cast<double>(std::numeric_limits<GLint>::min()) ||
        rounded > static_cast<double>(std::numeric_limits<GLint>::max()))
    {
      return std::nullopt;
    }
    return static_cast<int64_t>(rounded);
  };
  const auto x = roundedCoordinate(destination.x1);
  const auto top = roundedCoordinate(destination.y1);
  if (!x || !top)
    return std::nullopt;

  const int64_t y = static_cast<int64_t>(layout.backbufferPixelHeight) - *top - extent->height;
  if (y < std::numeric_limits<GLint>::min() || y > std::numeric_limits<GLint>::max())
    return std::nullopt;

  return PresenterDestinationViewport{static_cast<GLint>(*x), static_cast<GLint>(y),
                                      static_cast<GLsizei>(extent->width),
                                      static_cast<GLsizei>(extent->height)};
}

GLuint Compile(GLenum type, const char* source)
{
  const GLuint shader = glCreateShader(type);
  glShaderSource(shader, 1, &source, nullptr);
  glCompileShader(shader);
  GLint ok{};
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (!ok)
  {
    glDeleteShader(shader);
    return 0;
  }
  return shader;
}
} // namespace

COpenGLLibplaceboPresenter::COpenGLLibplaceboPresenter(
    CLibplaceboPresentationCoordinator& coordinator,
    const ILibplaceboBackend& backend,
    IRendererCompletionProvider& completionProvider,
    OpenGLLibplaceboPresenterApi api,
    CLibplaceboGpuStageFenceTrace* gpuStageFences)
  : m_coordinator(coordinator),
    m_backend(backend),
    m_completionProvider(completionProvider),
    m_gpuStageFences(gpuStageFences),
    m_api(api)
{
}

COpenGLLibplaceboPresenter::~COpenGLLibplaceboPresenter()
{
  DestroyDrawResources();
}

LibplaceboPresentationResult COpenGLLibplaceboPresenter::Present(
    const LibplaceboPresentationRequest& request)
{
  if (!request.IsExact())
  {
    LogCadencePresenterNoDraw(request,
                              KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_REQUEST_INVALID);
    return {request.work, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt, std::nullopt};
  }
  if (!request.layoutOwner->IsCurrent(*request.layout))
  {
    LogCadencePresenterNoDraw(request,
                              KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_LAYOUT_STALE);
    const auto& current = request.layoutOwner->Current();
    return {request.work,
            current && current->surface != request.layout->surface
                ? LibplaceboOperationStatus::STALE_SURFACE
                : LibplaceboOperationStatus::STALE_LAYOUT,
            std::nullopt, std::nullopt};
  }
  if (!request.authorizationValidator->IsCurrent(request.layout->authorization))
  {
    LogCadencePresenterNoDraw(
        request, KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_AUTHORIZATION_REVOKED);
    return {request.work, LibplaceboOperationStatus::PRESENTATION_REVOKED, std::nullopt,
            std::nullopt};
  }
  auto* target = request.targetBorrow->Resource();
  if (!target || !target->IsCurrentPresentableContent(request.presentation, request.content,
                                                      request.target.executionContext))
  {
    LogCadencePresenterNoDraw(request,
                              KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_TARGET_STALE);
    return {request.work, LibplaceboOperationStatus::STALE_TARGET, std::nullopt, std::nullopt};
  }

  const auto reservation = m_coordinator.Reserve(*target, request);
  if (!reservation.IsAccepted())
  {
    if (m_gpuStageFences)
      m_gpuStageFences->Snapshot("PRESENTER_RESERVATION_UNAVAILABLE");
    LogCadencePresenterNoDraw(
        request, KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_RESERVATION_UNAVAILABLE);
    return {request.work, reservation.status, std::nullopt, std::nullopt};
  }

  const auto backend = m_backend.Snapshot();
  if (!backend.IsReady() || backend.executionContext != request.target.executionContext ||
      backend.executionDomain != request.executionDomain)
  {
    static_cast<void>(m_coordinator.Cancel(*target, reservation.use));
    LogCadencePresenterNoDraw(
        request, KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_CONTEXT_UNAVAILABLE);
    return {request.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt, std::nullopt};
  }
  const auto completionReservation =
      m_completionProvider.Reserve(RendererCompletionKey::Presentation(reservation.use),
                                   backend.executionContext, backend.executionDomain);
  if (!completionReservation.IsAccepted())
  {
    static_cast<void>(m_coordinator.Cancel(*target, reservation.use));
    LogCadencePresenterNoDraw(
        request, KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_COMPLETION_UNAVAILABLE);
    return {request.work, ToStatus(completionReservation.status), std::nullopt, std::nullopt};
  }
  unsigned int textureTarget{}, framebuffer{};
  int internalFormat{};
  const unsigned int texture =
      m_api.unwrap ? m_api.unwrap(backend.gpu, request.targetBorrow->View().texture, &textureTarget,
                                  &internalFormat, &framebuffer)
                   : 0;
  if (!texture || textureTarget != GL_TEXTURE_2D)
  {
    if (m_completionProvider.CancelPreIssue(completionReservation.reservation) !=
            RendererCompletionProviderStatus::SUCCESS ||
        m_coordinator.Cancel(*target, reservation.use) != LibplaceboOperationStatus::SUCCESS)
    {
      LogCadencePresenterNoDraw(
          request, KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_UNWRAP_FAILED);
      return {request.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt, std::nullopt};
    }
    LogCadencePresenterNoDraw(request,
                              KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_UNWRAP_FAILED);
    return {request.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt, std::nullopt};
  }
  // A false draw result may follow native submission. Attach exact completion
  // evidence in either case before consuming the content/use transaction.
  const OpenGLLibplaceboNativeTarget nativeTarget{texture, textureTarget, internalFormat, framebuffer};
  const bool issued = m_api.draw ? m_api.draw(nativeTarget, *request.layout)
                                 : DrawTexturedQuad(nativeTarget, *request.layout);
  if (KODI::VIDEO::CPresentationCadenceTrace::IsEnabled())
  {
    const auto serials = KODI::VIDEO::CPresentationCadenceTrace::CurrentSerials();
    if (issued)
    {
      KODI::VIDEO::CPresentationCadenceTrace::RecordVideoDraw();
      CLog::LogF(
          LOGDEBUG,
          "STAGE5-CADENCE video-draw loop={} swap={} current={} past={} work={} "
          "identity={}:{}:{} texture={} authorization=true draw=true",
          serials.renderLoopSerial, serials.swapSerial,
          request.work.resource.primaryHandle ? request.work.resource.primaryHandle->ToString()
                                              : "none",
          request.diagnosticPastHandle.ToString(), request.work.workGeneration,
          request.presentation.epoch, request.presentation.sequence,
          request.presentation.timelineGeneration, nativeTarget.texture);
    }
    else
    {
      KODI::VIDEO::CPresentationCadenceTrace::RecordNoDraw(
          KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_DRAW_DECLINED);
      CLog::LogF(
          LOGDEBUG,
          "STAGE5-CADENCE video-no-draw loop={} swap={} current={} past={} work={} "
          "identity={}:{}:{} reason={}",
          serials.renderLoopSerial, serials.swapSerial,
          request.work.resource.primaryHandle ? request.work.resource.primaryHandle->ToString()
                                              : "none",
          request.diagnosticPastHandle.ToString(), request.work.workGeneration,
          request.presentation.epoch, request.presentation.sequence,
          request.presentation.timelineGeneration,
          KODI::VIDEO::PresentationCadenceNoDrawReasonName(
              KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_DRAW_DECLINED));
    }
  }

  if (issued && m_gpuStageFences)
  {
    GLint drawFramebuffer{};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFramebuffer);
    m_gpuStageFences->IssuePresenterFence(
        backend, request.work, request.presentation, nativeTarget.texture,
        static_cast<unsigned int>(drawFramebuffer));
  }
  const auto attach = m_completionProvider.AttachAfterIssue(completionReservation.reservation);
  if (attach != RendererCompletionProviderStatus::SUCCESS)
  {
    static_cast<void>(m_coordinator.Submit(*target, reservation.use, false));
    return {request.work, ToStatus(attach), std::nullopt, reservation.use};
  }
  const auto submit = m_coordinator.Submit(*target, reservation.use, issued);
  if (KODI::VIDEO::CPresentationCadenceTrace::IsEnabled() &&
      submit != LibplaceboOperationStatus::SUCCESS)
  {
    LogCadencePresenterNoDraw(
        request, KODI::VIDEO::PresentationCadenceNoDrawReason::PRESENTER_SUBMISSION_DECLINED);
  }
  return {request.work, submit, std::nullopt, reservation.use, issued};
}

bool COpenGLLibplaceboPresenter::EnsureDrawResources()
{
  if (m_program && m_uncoveredProgram && m_vao && m_nearestSampler && m_linearSampler)
    return true;

  DestroyDrawResources();

  constexpr const char* vertexSource =
      "#version 150\n"
      "out vec2 v_texcoord;\n"
      "void main() {\n"
      "  const vec2 positions[4] = vec2[](\n"
      "      vec2(-1.0, 1.0), vec2(1.0, 1.0),\n"
      "      vec2(-1.0, -1.0), vec2(1.0, -1.0));\n"
      "  const vec2 texcoords[4] = vec2[](\n"
      "      vec2(0.0, 0.0), vec2(1.0, 0.0),\n"
      "      vec2(0.0, 1.0), vec2(1.0, 1.0));\n"
      "  gl_Position = vec4(positions[gl_VertexID], 0.0, 1.0);\n"
      "  v_texcoord = texcoords[gl_VertexID];\n"
      "}\n";
  constexpr const char* fragmentSource =
      "#version 150\n"
      "uniform sampler2D u_texture; in vec2 v_texcoord; out vec4 out_color;\n"
      "void main() { out_color = texture(u_texture, v_texcoord); }\n";
  constexpr const char* uncoveredFragmentSource =
      "#version 150\n"
      "out vec4 out_color;\n"
      "void main() { out_color = vec4(0.0, 0.0, 0.0, 1.0); }\n";

  const GLuint vertex = Compile(GL_VERTEX_SHADER, vertexSource);
  const GLuint fragment = Compile(GL_FRAGMENT_SHADER, fragmentSource);
  const GLuint uncoveredFragment = Compile(GL_FRAGMENT_SHADER, uncoveredFragmentSource);
  if (!vertex || !fragment || !uncoveredFragment)
  {
    if (vertex)
      glDeleteShader(vertex);
    if (fragment)
      glDeleteShader(fragment);
    if (uncoveredFragment)
      glDeleteShader(uncoveredFragment);
    return false;
  }

  m_program = glCreateProgram();
  m_uncoveredProgram = glCreateProgram();
  if (!m_program || !m_uncoveredProgram)
  {
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    glDeleteShader(uncoveredFragment);
    DestroyDrawResources();
    return false;
  }

  glAttachShader(m_program, vertex);
  glAttachShader(m_program, fragment);
  glLinkProgram(m_program);
  GLint linked{};
  glGetProgramiv(m_program, GL_LINK_STATUS, &linked);

  glAttachShader(m_uncoveredProgram, vertex);
  glAttachShader(m_uncoveredProgram, uncoveredFragment);
  glLinkProgram(m_uncoveredProgram);
  GLint uncoveredLinked{};
  glGetProgramiv(m_uncoveredProgram, GL_LINK_STATUS, &uncoveredLinked);

  glDeleteShader(vertex);
  glDeleteShader(fragment);
  glDeleteShader(uncoveredFragment);
  if (!linked || !uncoveredLinked)
  {
    DestroyDrawResources();
    return false;
  }

  m_textureUniform = glGetUniformLocation(m_program, "u_texture");
  if (m_textureUniform < 0)
  {
    DestroyDrawResources();
    return false;
  }

  glGenVertexArrays(1, &m_vao);
  glGenSamplers(1, &m_nearestSampler);
  glGenSamplers(1, &m_linearSampler);
  if (!m_vao || !m_nearestSampler || !m_linearSampler)
  {
    DestroyDrawResources();
    return false;
  }

  const auto configureSampler = [](GLuint sampler, GLint filter)
  {
    glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, filter);
    glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, filter);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  };
  configureSampler(m_nearestSampler, GL_NEAREST);
  configureSampler(m_linearSampler, GL_LINEAR);

  if (glGetError() != GL_NO_ERROR)
  {
    DestroyDrawResources();
    return false;
  }

  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO presenter resources created program={} vao={} "
            "nearestSampler={} linearSampler={}",
            m_program, m_vao, m_nearestSampler, m_linearSampler);
  return true;
}

void COpenGLLibplaceboPresenter::DestroyDrawResources() noexcept
{
  if (m_vao)
    glDeleteVertexArrays(1, &m_vao);
  if (m_nearestSampler)
    glDeleteSamplers(1, &m_nearestSampler);
  if (m_linearSampler)
    glDeleteSamplers(1, &m_linearSampler);
  if (m_program)
    glDeleteProgram(m_program);
  if (m_uncoveredProgram)
    glDeleteProgram(m_uncoveredProgram);
  m_vao = 0;
  m_nearestSampler = 0;
  m_linearSampler = 0;
  m_program = 0;
  m_uncoveredProgram = 0;
  m_textureUniform = -1;
}

bool COpenGLLibplaceboPresenter::DrawTexturedQuad(
    const OpenGLLibplaceboNativeTarget& target, const LibplaceboPresentationLayoutSnapshot& layout)
{
  if (!target.texture || target.textureTarget != GL_TEXTURE_2D || !layout.IsStructurallyValid())
    return false;

  COpenGLPresenterStateGuard guard;
  if (!EnsureDrawResources())
    return false;

  const auto destinationViewport = ResolvePresenterDestinationViewport(layout);
  if (!destinationViewport)
    return false;

  glBindVertexArray(m_vao);
  glViewport(0, 0, layout.backbufferPixelWidth, layout.backbufferPixelHeight);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  // Standalone owns the complete video presentation layer, not only the
  // destination quad. Repaint letterbox/pillarbox regions every presentation
  // so GUI pixels from an earlier frame cannot survive outside the video.
  DrawUncoveredPresentationRegions(layout, m_uncoveredProgram);

  glViewport(destinationViewport->x, destinationViewport->y, destinationViewport->width,
             destinationViewport->height);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, target.texture);
  // The target is borrowed libplacebo content; sampling state belongs to the presenter.
  const GLuint sampler = layout.sampling == LibplaceboPresentationSampling::NEAREST
                             ? m_nearestSampler
                             : m_linearSampler;
  glBindSampler(0, sampler);
  glUseProgram(m_program);
  glUniform1i(m_textureUniform, 0);
  glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
  return true;
}

} // namespace KODI::VIDEO::LIBPLACEBO
