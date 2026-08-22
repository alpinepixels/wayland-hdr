/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboCompletion.h"
#include "LibplaceboPresenter.h"

#include <libplacebo/opengl.h>

namespace KODI::VIDEO::LIBPLACEBO
{
class CLibplaceboGpuStageFenceTrace;
/* Backend-private facts, valid only while the target borrow is alive. */
struct OpenGLLibplaceboNativeTarget
{
  unsigned int texture{};
  unsigned int textureTarget{};
  int internalFormat{};
  unsigned int framebuffer{};
};

/* Narrow deterministic seam; no native fact leaves this OpenGL boundary. */
struct OpenGLLibplaceboPresenterApi
{
  unsigned int (*unwrap)(pl_gpu, pl_tex, unsigned int*, int*, unsigned int*){pl_opengl_unwrap};
  bool (*draw)(const OpenGLLibplaceboNativeTarget&, const LibplaceboPresentationLayoutSnapshot&);
  bool (*captureFrozenOutput)(const OpenGLLibplaceboNativeTarget&,
                              uint32_t,
                              uint32_t,
                              OpenGLLibplaceboNativeTarget*){};
  void (*destroyFrozenOutput)(OpenGLLibplaceboNativeTarget*){};
};

class COpenGLLibplaceboPresenter final : public ILibplaceboPresenter
{
public:
  explicit COpenGLLibplaceboPresenter(CLibplaceboPresentationCoordinator& coordinator,
                                      const ILibplaceboBackend& backend,
                                      IRendererCompletionProvider& completionProvider,
                                      OpenGLLibplaceboPresenterApi api = {},
                                      CLibplaceboGpuStageFenceTrace* gpuStageFences = nullptr);
  ~COpenGLLibplaceboPresenter() override;

  [[nodiscard]] LibplaceboPresentationResult Present(
      const LibplaceboPresentationRequest& request) override;
  [[nodiscard]] bool HasFrozenOutputDiagnosticCapture() const
  {
    return m_frozenOutput.texture != 0;
  }
  [[nodiscard]] unsigned int FrozenOutputDiagnosticTexture() const { return m_frozenOutput.texture; }
  [[nodiscard]] const RendererWorkIdentity& FrozenOutputDiagnosticCapturedWork() const
  {
    return m_frozenCapturedWork;
  }
  [[nodiscard]] LibplaceboOperationStatus PresentFrozenOutputDiagnostic(
      const LibplaceboPresentationLayoutSnapshot& layout,
      const CLibplaceboPresentationLayoutOwner& layoutOwner,
      const ILibplaceboPresentationAuthorizationValidator& authorizationValidator);

private:
  [[nodiscard]] bool EnsureDrawResources();
  void DestroyDrawResources() noexcept;
  [[nodiscard]] bool CaptureFrozenOutput(const OpenGLLibplaceboNativeTarget& source,
                                         uint32_t width,
                                         uint32_t height,
                                         OpenGLLibplaceboNativeTarget* frozen);
  void DestroyFrozenOutput() noexcept;
  void LogDiagnosticGlError(const char* boundary) const;
  bool DrawTexturedQuad(const OpenGLLibplaceboNativeTarget& target,
                        const LibplaceboPresentationLayoutSnapshot& layout);
  CLibplaceboPresentationCoordinator& m_coordinator;
  const ILibplaceboBackend& m_backend;
  IRendererCompletionProvider& m_completionProvider;
  CLibplaceboGpuStageFenceTrace* m_gpuStageFences{};
  OpenGLLibplaceboPresenterApi m_api;
  unsigned int m_program{};
  unsigned int m_vao{};
  unsigned int m_vbo{};
  unsigned int m_ebo{};
  int m_textureUniform{-1};
  bool m_frozenOutputDiagnostic{};
  bool m_frozenOutputStopRenderDiagnostic{};
  OpenGLLibplaceboNativeTarget m_frozenOutput;
  uint32_t m_frozenWidth{};
  uint32_t m_frozenHeight{};
  RendererWorkIdentity m_frozenCapturedWork;
  VideoPictureIdentity m_frozenCapturedPresentation;
};
} // namespace KODI::VIDEO::LIBPLACEBO
