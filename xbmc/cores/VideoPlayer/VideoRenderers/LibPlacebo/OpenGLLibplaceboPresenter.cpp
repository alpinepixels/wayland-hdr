/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "OpenGLLibplaceboPresenter.h"

#include "system_gl.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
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

class COpenGLPresenterStateGuard
{
public:
  COpenGLPresenterStateGuard()
  {
    glGetIntegerv(GL_CURRENT_PROGRAM, &m_program);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &m_vao);
    if (std::getenv("KODI_P2_2_VAO_TRANSITION_OBSERVER") != nullptr)
      CLog::Log(LOGWARNING,
                "P2.2 VAO transition observer source=PresenterStateGuard site=capture vao={}",
                m_vao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &m_arrayBuffer);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &m_elementBuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &m_readFramebuffer);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &m_drawFramebuffer);
    glGetIntegerv(GL_VIEWPORT, m_viewport.data());
    glGetIntegerv(GL_SCISSOR_BOX, m_scissorBox.data());
    glGetIntegerv(GL_ACTIVE_TEXTURE, &m_activeTexture);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &m_texture2D);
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
    if (std::getenv("KODI_P2_2_VAO_TRANSITION_OBSERVER") != nullptr)
      CLog::Log(LOGWARNING,
                "P2.2 VAO transition observer source=PresenterStateGuard site=pre-restore vao={}",
                m_vao);
    glBindVertexArray(m_vao);
    if (std::getenv("KODI_P2_2_VAO_TRANSITION_OBSERVER") != nullptr)
    {
      GLint p22RestoredVao = 0;
      glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &p22RestoredVao);
      CLog::Log(LOGWARNING,
                "P2.2 VAO transition observer source=PresenterStateGuard site=post-restore vao={} requested={}",
                p22RestoredVao, m_vao);
    }
    glBindBuffer(GL_ARRAY_BUFFER, m_arrayBuffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_elementBuffer);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, m_readFramebuffer);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, m_drawFramebuffer);
    glViewport(m_viewport[0], m_viewport[1], m_viewport[2], m_viewport[3]);
    glScissor(m_scissorBox[0], m_scissorBox[1], m_scissorBox[2], m_scissorBox[3]);
    SetEnabled(GL_SCISSOR_TEST, m_scissor);
    glActiveTexture(m_activeTexture);
    glBindTexture(GL_TEXTURE_2D, m_texture2D);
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
      m_drawFramebuffer{}, m_activeTexture{}, m_texture2D{}, m_blendSrcRgb{}, m_blendDstRgb{},
      m_blendSrcAlpha{}, m_blendDstAlpha{}, m_blendEquationRgb{}, m_blendEquationAlpha{},
      m_depthFunc{};
  std::array<GLint, 4> m_viewport{}, m_scissorBox{};
  std::array<GLboolean, 4> m_colorMask{};
  GLboolean m_depthMask{};
  GLboolean m_scissor{}, m_blend{}, m_depth{}, m_cull{}, m_framebufferSrgb{};
};

struct PixelFingerprint
{
  bool valid{false};
  uint64_t hash{1469598103934665603ULL};
};

void HashPixel(PixelFingerprint& fingerprint, const std::array<float, 4>& pixel)
{
  const auto* bytes = reinterpret_cast<const unsigned char*>(pixel.data());
  for (std::size_t i = 0; i < sizeof(float) * pixel.size(); ++i)
  {
    fingerprint.hash ^= bytes[i];
    fingerprint.hash *= 1099511628211ULL;
  }
}

GLint SampleCoordinate(float first, float second, unsigned int index, uint32_t extent)
{
  if (extent == 0)
    return 0;

  const float fraction = static_cast<float>(index + 1) / 5.0F;
  const float coordinate = first + (second - first) * fraction;
  if (coordinate <= 0.0F)
    return 0;
  if (coordinate >= static_cast<float>(extent - 1))
    return static_cast<GLint>(extent - 1);
  return static_cast<GLint>(coordinate);
}

PixelFingerprint FingerprintBoundReadFramebuffer(uint32_t width,
                                                 uint32_t height,
                                                 float left,
                                                 float bottom,
                                                 float right,
                                                 float top)
{
  PixelFingerprint fingerprint;
  if (width == 0 || height == 0)
    return fingerprint;

  fingerprint.valid = true;
  for (unsigned int y = 0; y < 4; ++y)
  {
    const GLint sampleY = SampleCoordinate(bottom, top, y, height);
    for (unsigned int x = 0; x < 4; ++x)
    {
      const GLint sampleX = SampleCoordinate(left, right, x, width);
      std::array<float, 4> pixel{};
      glReadPixels(sampleX, sampleY, 1, 1, GL_RGBA, GL_FLOAT, pixel.data());
      HashPixel(fingerprint, pixel);
    }
  }
  return fingerprint;
}

PixelFingerprint FingerprintTargetTexture(const OpenGLLibplaceboNativeTarget& target,
                                          uint32_t width,
                                          uint32_t height)
{
  PixelFingerprint fingerprint;
  if (!target.texture || target.textureTarget != GL_TEXTURE_2D || width == 0 || height == 0)
    return fingerprint;

  GLint previousReadFramebuffer{};
  GLint previousReadBuffer{};
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousReadFramebuffer);
  glGetIntegerv(GL_READ_BUFFER, &previousReadBuffer);

  GLuint framebuffer{};
  glGenFramebuffers(1, &framebuffer);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, framebuffer);
  glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target.texture, 0);
  if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE)
  {
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    fingerprint = FingerprintBoundReadFramebuffer(
        width, height, 0.0F, 0.0F, static_cast<float>(width), static_cast<float>(height));
  }

  glBindFramebuffer(GL_READ_FRAMEBUFFER, previousReadFramebuffer);
  glReadBuffer(previousReadBuffer);
  glDeleteFramebuffers(1, &framebuffer);
  return fingerprint;
}

PixelFingerprint FingerprintCurrentBackbuffer(const LibplaceboPresentationLayoutSnapshot& layout)
{
  PixelFingerprint fingerprint;
  if (!layout.IsStructurallyValid())
    return fingerprint;

  GLint previousReadFramebuffer{};
  GLint previousReadBuffer{};
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &previousReadFramebuffer);
  glGetIntegerv(GL_READ_BUFFER, &previousReadBuffer);

  glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
  glReadBuffer(GL_BACK);
  fingerprint = FingerprintBoundReadFramebuffer(
      layout.backbufferPixelWidth, layout.backbufferPixelHeight, layout.destination[0].x,
      layout.destination[0].y, layout.destination[2].x, layout.destination[2].y);

  glBindFramebuffer(GL_READ_FRAMEBUFFER, previousReadFramebuffer);
  glReadBuffer(previousReadBuffer);
  return fingerprint;
}

void ClearUncoveredPresentationRegions(const LibplaceboPresentationLayoutSnapshot& layout)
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

  // Clear through the fractional video edge. The subsequent video draw
  // overwrites any sub-pixel overlap, while no stale GUI pixel can survive
  // immediately outside the destination quad.
  const int left = std::clamp(static_cast<int>(std::ceil(minX)), 0, width);
  const int right = std::clamp(static_cast<int>(std::floor(maxX)), 0, width);
  const int bottom = std::clamp(static_cast<int>(std::ceil(minY)), 0, height);
  const int top = std::clamp(static_cast<int>(std::floor(maxY)), 0, height);

  GLfloat previousClearColor[4]{};
  glGetFloatv(GL_COLOR_CLEAR_VALUE, previousClearColor);

  glEnable(GL_SCISSOR_TEST);
  glClearColor(0.0f, 0.0f, 0.0f, 1.0f);

  const auto clear = [](int x, int y, int w, int h)
  {
    if (w <= 0 || h <= 0)
      return;
    glScissor(x, y, w, h);
    glClear(GL_COLOR_BUFFER_BIT);
  };

  clear(0, 0, left, height);
  clear(right, 0, width - right, height);

  const int interiorWidth = std::max(0, right - left);
  clear(left, 0, interiorWidth, bottom);
  clear(left, top, interiorWidth, height - top);

  glClearColor(previousClearColor[0], previousClearColor[1],
               previousClearColor[2], previousClearColor[3]);
  glDisable(GL_SCISSOR_TEST);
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
    OpenGLLibplaceboPresenterApi api)
  : m_coordinator(coordinator),
    m_backend(backend),
    m_completionProvider(completionProvider),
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
    return {request.work, LibplaceboOperationStatus::INVALID_REQUEST, std::nullopt, std::nullopt};
  if (!request.layoutOwner->IsCurrent(*request.layout))
  {
    const auto& current = request.layoutOwner->Current();
    return {request.work,
            current && current->surface != request.layout->surface
                ? LibplaceboOperationStatus::STALE_SURFACE
                : LibplaceboOperationStatus::STALE_LAYOUT,
            std::nullopt, std::nullopt};
  }
  if (!request.authorizationValidator->IsCurrent(request.layout->authorization))
    return {request.work, LibplaceboOperationStatus::PRESENTATION_REVOKED, std::nullopt,
            std::nullopt};
  auto* target = request.targetBorrow->Resource();
  if (!target || !target->IsCurrentPresentableContent(request.presentation, request.content,
                                                      request.target.executionContext))
    return {request.work, LibplaceboOperationStatus::STALE_TARGET, std::nullopt, std::nullopt};

  const auto reservation = m_coordinator.Reserve(*target, request);
  if (!reservation.IsAccepted())
    return {request.work, reservation.status, std::nullopt, std::nullopt};

  const auto backend = m_backend.Snapshot();
  if (!backend.IsReady() || backend.executionContext != request.target.executionContext ||
      backend.executionDomain != request.executionDomain)
  {
    static_cast<void>(m_coordinator.Cancel(*target, reservation.use));
    return {request.work, LibplaceboOperationStatus::STALE_CONTEXT, std::nullopt, std::nullopt};
  }
  const auto completionReservation =
      m_completionProvider.Reserve(RendererCompletionKey::Presentation(reservation.use),
                                   backend.executionContext, backend.executionDomain);
  if (!completionReservation.IsAccepted())
  {
    static_cast<void>(m_coordinator.Cancel(*target, reservation.use));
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
      return {request.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt, std::nullopt};
    return {request.work, LibplaceboOperationStatus::BACKEND_ERROR, std::nullopt, std::nullopt};
  }
  // A false draw result may follow native submission. Attach exact completion
  // evidence in either case before consuming the content/use transaction.
  const OpenGLLibplaceboNativeTarget nativeTarget{texture, textureTarget, internalFormat, framebuffer};
  const bool observePixels = std::getenv("KODI_STANDALONE_PIXEL_FINGERPRINT_OBSERVER") != nullptr;
  static uint64_t lastObservedWorkGeneration{};
  const uint64_t observedWorkGeneration = request.work.workGeneration;
  const bool sparseCheckpoint =
      observedWorkGeneration != 0 && observedWorkGeneration <= 512 &&
      (observedWorkGeneration & (observedWorkGeneration - 1)) == 0;
  const bool observeThisWork =
      observePixels && sparseCheckpoint && observedWorkGeneration != lastObservedWorkGeneration;
  PixelFingerprint targetFingerprint;
  PixelFingerprint backbufferBeforeFingerprint;
  GLint presenterDrawFramebuffer = 0;
  GLint presenterReadFramebuffer = 0;
  std::array<GLint, 4> presenterViewport{};
  if (observeThisWork)
  {
    const auto& descriptor = request.targetBorrow->View().descriptor;
    targetFingerprint = FingerprintTargetTexture(nativeTarget, descriptor.width, descriptor.height);
    backbufferBeforeFingerprint = FingerprintCurrentBackbuffer(*request.layout);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &presenterDrawFramebuffer);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &presenterReadFramebuffer);
    glGetIntegerv(GL_VIEWPORT, presenterViewport.data());
  }

  const bool issued = m_api.draw ? m_api.draw(nativeTarget, *request.layout)
                                 : DrawTexturedQuad(nativeTarget, *request.layout);

  if (std::getenv("KODI_STANDALONE_GPU_STAGE_BARRIER") != nullptr)
  {
    CLog::Log(LOGWARNING,
              "STANDALONE-GPU-STAGE-BARRIER stage=present begin work={} texture={} issued={}",
              request.work.workGeneration, nativeTarget.texture, issued);
    glFinish();
    CLog::Log(LOGWARNING,
              "STANDALONE-GPU-STAGE-BARRIER stage=present end work={} texture={} issued={}",
              request.work.workGeneration, nativeTarget.texture, issued);
  }

  if (observeThisWork)
  {
    const auto backbufferFingerprint = FingerprintCurrentBackbuffer(*request.layout);
    const auto& descriptor = request.targetBorrow->View().descriptor;
    CLog::Log(LOGWARNING,
              "STANDALONE-PRESENTER-WRITE work={} issued={} drawFbo={} readFbo={} "
              "viewport={},{},{},{} destination={:.3f},{:.3f}->{:.3f},{:.3f} "
              "beforeValid={} beforeHash={} afterValid={} afterHash={} changed={}",
              request.work.workGeneration, issued, presenterDrawFramebuffer, presenterReadFramebuffer,
              presenterViewport[0], presenterViewport[1], presenterViewport[2], presenterViewport[3],
              request.layout->destination[0].x, request.layout->destination[0].y,
              request.layout->destination[2].x, request.layout->destination[2].y,
              backbufferBeforeFingerprint.valid, backbufferBeforeFingerprint.hash,
              backbufferFingerprint.valid, backbufferFingerprint.hash,
              backbufferBeforeFingerprint.valid && backbufferFingerprint.valid &&
                  backbufferBeforeFingerprint.hash != backbufferFingerprint.hash);
    CLog::Log(LOGWARNING,
              "STANDALONE-PIXEL-FINGERPRINT work={} content={} presentation={}:{}:{} "
              "target={}x{} tex={} unwrapFbo={} targetValid={} targetHash={} "
              "backbuffer={}x{} backbufferValid={} backbufferHash={}",
              request.work.workGeneration, request.content.contentGeneration,
              request.presentation.epoch, request.presentation.sequence,
              request.presentation.timelineGeneration, descriptor.width, descriptor.height,
              texture, framebuffer, targetFingerprint.valid, targetFingerprint.hash,
              request.layout->backbufferPixelWidth, request.layout->backbufferPixelHeight,
              backbufferFingerprint.valid, backbufferFingerprint.hash);
    lastObservedWorkGeneration = request.work.workGeneration;
  }

  const auto attach = m_completionProvider.AttachAfterIssue(completionReservation.reservation);
  if (attach != RendererCompletionProviderStatus::SUCCESS)
  {
    static_cast<void>(m_coordinator.Submit(*target, reservation.use, false));
    return {request.work, ToStatus(attach), std::nullopt, reservation.use};
  }
  const auto submit = m_coordinator.Submit(*target, reservation.use, issued);
  return {request.work, submit, std::nullopt, reservation.use};
}

bool COpenGLLibplaceboPresenter::EnsureDrawResources()
{
  if (m_program && m_vao && m_vbo && m_ebo)
    return true;

  DestroyDrawResources();

  constexpr const char* vertexSource =
      "#version 150\n"
      "in vec2 a_position; in vec2 a_texcoord; out vec2 v_texcoord;\n"
      "void main() { gl_Position = vec4(a_position, 0.0, 1.0); v_texcoord = a_texcoord; }\n";
  constexpr const char* fragmentSource =
      "#version 150\n"
      "uniform sampler2D u_texture; in vec2 v_texcoord; out vec4 out_color;\n"
      "void main() { out_color = texture(u_texture, v_texcoord); }\n";

  const GLuint vertex = Compile(GL_VERTEX_SHADER, vertexSource);
  const GLuint fragment = Compile(GL_FRAGMENT_SHADER, fragmentSource);
  if (!vertex || !fragment)
  {
    if (vertex)
      glDeleteShader(vertex);
    if (fragment)
      glDeleteShader(fragment);
    return false;
  }

  m_program = glCreateProgram();
  glAttachShader(m_program, vertex);
  glAttachShader(m_program, fragment);
  glBindAttribLocation(m_program, 0, "a_position");
  glBindAttribLocation(m_program, 1, "a_texcoord");
  glLinkProgram(m_program);
  GLint linked{};
  glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
  glDeleteShader(vertex);
  glDeleteShader(fragment);
  if (!linked)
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
  glGenBuffers(1, &m_vbo);
  glGenBuffers(1, &m_ebo);
  if (!m_vao || !m_vbo || !m_ebo)
  {
    DestroyDrawResources();
    return false;
  }

  constexpr std::array<GLubyte, 4> indices{0, 1, 3, 2};
  glBindVertexArray(m_vao);
  glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof(std::array<float, 16>), nullptr, GL_STREAM_DRAW);
  glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, m_ebo);
  glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices.data(), GL_STATIC_DRAW);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), nullptr);
  glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float),
                        reinterpret_cast<const void*>(2 * sizeof(float)));
  glEnableVertexAttribArray(0);
  glEnableVertexAttribArray(1);

  if (glGetError() != GL_NO_ERROR)
  {
    DestroyDrawResources();
    return false;
  }

  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO presenter resources created program={} vao={} vbo={} ebo={}",
            m_program, m_vao, m_vbo, m_ebo);
  return true;
}

void COpenGLLibplaceboPresenter::DestroyDrawResources() noexcept
{
  if (m_vbo)
    glDeleteBuffers(1, &m_vbo);
  if (m_ebo)
    glDeleteBuffers(1, &m_ebo);
  if (m_vao)
    glDeleteVertexArrays(1, &m_vao);
  if (m_program)
    glDeleteProgram(m_program);
  m_vbo = 0;
  m_ebo = 0;
  m_vao = 0;
  m_program = 0;
  m_textureUniform = -1;
}

bool COpenGLLibplaceboPresenter::DrawTexturedQuad(
    const OpenGLLibplaceboNativeTarget& target, const LibplaceboPresentationLayoutSnapshot& layout)
{
  if (!target.texture || target.textureTarget != GL_TEXTURE_2D || !layout.IsStructurallyValid())
    return false;
  if (std::getenv("KODI_P2_2_PRESENTER_VAO_DELETE_OBSERVER") != nullptr)
  {
    GLint p22EntryVao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &p22EntryVao);
    CLog::Log(LOGWARNING,
              "P2.2 presenter VAO delete observer site=entry vao={}",
              p22EntryVao);
  }

  COpenGLPresenterStateGuard guard;
  if (!EnsureDrawResources())
    return false;

  std::array<float, 16> vertices{};
  for (unsigned int i = 0; i < 4; ++i)
  {
    vertices[i * 4] = 2.0F * layout.destination[i].x / layout.backbufferPixelWidth - 1.0F;
    vertices[i * 4 + 1] = 1.0F - 2.0F * layout.destination[i].y / layout.backbufferPixelHeight;
  }
  vertices[2] = 0.0F;
  vertices[3] = 0.0F;
  vertices[6] = 1.0F;
  vertices[7] = 0.0F;
  vertices[10] = 1.0F;
  vertices[11] = 1.0F;
  vertices[14] = 0.0F;
  vertices[15] = 1.0F;

  glBindVertexArray(m_vao);
  glBindBuffer(GL_ARRAY_BUFFER, m_vbo);
  glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vertices), vertices.data());
  glViewport(0, 0, layout.backbufferPixelWidth, layout.backbufferPixelHeight);
  glDisable(GL_SCISSOR_TEST);
  glDisable(GL_BLEND);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_CULL_FACE);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);

  // Standalone owns the complete video presentation layer, not only the
  // destination quad. Repaint letterbox/pillarbox regions every presentation
  // so GUI pixels from an earlier frame cannot survive outside the video.
  ClearUncoveredPresentationRegions(layout);

  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, target.texture);
  const GLint filter =
      layout.sampling == LibplaceboPresentationSampling::NEAREST ? GL_NEAREST : GL_LINEAR;
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
  glUseProgram(m_program);
  glUniform1i(m_textureUniform, 0);
  glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_BYTE, nullptr);
  return glGetError() == GL_NO_ERROR;
}

} // namespace KODI::VIDEO::LIBPLACEBO
