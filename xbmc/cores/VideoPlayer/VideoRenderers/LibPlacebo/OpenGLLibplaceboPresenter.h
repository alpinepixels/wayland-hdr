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
                                      OpenGLLibplaceboPresenterApi api = {});

  [[nodiscard]] LibplaceboPresentationResult Present(
      const LibplaceboPresentationRequest& request) override;

private:
  static bool DrawTexturedQuad(const OpenGLLibplaceboNativeTarget& target,
                               const LibplaceboPresentationLayoutSnapshot& layout);
  CLibplaceboPresentationCoordinator& m_coordinator;
  const ILibplaceboBackend& m_backend;
  IRendererCompletionProvider& m_completionProvider;
  OpenGLLibplaceboPresenterApi m_api;
};
} // namespace KODI::VIDEO::LIBPLACEBO
