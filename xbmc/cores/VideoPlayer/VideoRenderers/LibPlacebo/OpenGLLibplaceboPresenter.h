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

private:
  [[nodiscard]] bool EnsureDrawResources();
  void DestroyDrawResources() noexcept;
  bool DrawTexturedQuad(const OpenGLLibplaceboNativeTarget& target,
                        const LibplaceboPresentationLayoutSnapshot& layout);
  CLibplaceboPresentationCoordinator& m_coordinator;
  const ILibplaceboBackend& m_backend;
  IRendererCompletionProvider& m_completionProvider;
  CLibplaceboGpuStageFenceTrace* m_gpuStageFences{};
  OpenGLLibplaceboPresenterApi m_api;
  unsigned int m_program{};
  unsigned int m_uncoveredProgram{};
  unsigned int m_vao{};
  unsigned int m_nearestSampler{};
  unsigned int m_linearSampler{};
  int m_textureUniform{-1};
};
} // namespace KODI::VIDEO::LIBPLACEBO
