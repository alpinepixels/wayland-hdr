/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboBackend.h"
#include "LibplaceboCompletion.h"

#include <cstdint>
#include <memory>

#include "system_gl.h"

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * Backend-private native seam for deterministic completion-provider tests.
 * GLsync and all GL result values remain inside this OpenGL-only boundary.
 */
struct OpenGLLibplaceboCompletionApi
{
  GLsync (*fenceSync)(GLenum condition, GLbitfield flags){glFenceSync};
  GLenum (*clientWaitSync)(GLsync sync, GLbitfield flags, GLuint64 timeout){glClientWaitSync};
  void (*deleteSync)(GLsync sync){glDeleteSync};
};

/*!
 * Owns OpenGL completion evidence for exact S10.1 reservations. The generic
 * interface exposes only generic reservation/result values; GLsync never
 * leaves this provider.
 */
class COpenGLLibplaceboCompletionProvider final : public IRendererCompletionProvider
{
public:
  COpenGLLibplaceboCompletionProvider(const ILibplaceboBackend& backend,
                                      uint32_t capacity,
                                      OpenGLLibplaceboCompletionApi api = {});
  ~COpenGLLibplaceboCompletionProvider() override;

  COpenGLLibplaceboCompletionProvider(const COpenGLLibplaceboCompletionProvider&) = delete;
  COpenGLLibplaceboCompletionProvider& operator=(const COpenGLLibplaceboCompletionProvider&) =
      delete;

  [[nodiscard]] RendererCompletionReservationResult Reserve(
      const RendererCompletionKey& key,
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain) override;
  [[nodiscard]] RendererCompletionProviderStatus CancelPreIssue(
      const RendererCompletionReservation& reservation) override;
  [[nodiscard]] RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& reservation) override;
  [[nodiscard]] RendererCompletionPollBatch Poll(const GraphicsExecutionContextIdentity& context,
                                                 const LibplaceboExecutionDomain& domain) override;
  [[nodiscard]] RendererCompletionProviderStatus RemoveTerminal(
      const RendererCompletionReservation& reservation) override;
  [[nodiscard]] RendererCompletionRegistrySnapshot Snapshot() const override;

private:
  struct NativeRegistry;

  [[nodiscard]] RendererCompletionProviderStatus Admit(
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain,
      bool requireCompletionCapability) const;

  const ILibplaceboBackend& m_backend;
  OpenGLLibplaceboCompletionApi m_api;
  uint32_t m_capacity{};
  std::unique_ptr<NativeRegistry> m_registry;
};

} // namespace KODI::VIDEO::LIBPLACEBO
