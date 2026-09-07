/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "LibplaceboRenderTarget.h"

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{
struct OpenGLLibplaceboRenderTargetApi
{
  pl_fmt (*findFormat)(pl_gpu, enum pl_fmt_type, int, int, int, enum pl_fmt_caps){pl_find_fmt};
  pl_tex (*createTexture)(pl_gpu, const pl_tex_params*){pl_tex_create};
  void (*destroyTexture)(pl_gpu, pl_tex*){pl_tex_destroy};
};
class COpenGLLibplaceboRenderTargetProvider final : public IBackendRenderTargetRealizer
{
public:
  explicit COpenGLLibplaceboRenderTargetProvider(OpenGLLibplaceboRenderTargetApi api = {});
  [[nodiscard]] LibplaceboRenderTargetAdmission CanProvide(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetRequest& request) const override;
  [[nodiscard]] LibplaceboRenderTargetResult Create(
      const LibplaceboBackendSnapshot& backend,
      const LibplaceboRenderTargetRequest& request) override;
  [[nodiscard]] LibplaceboRenderTargetStatus Retire(
      LibplaceboRenderTargetResource& target,
      const LibplaceboBackendSnapshot& backend) const override;

private:
  [[nodiscard]] std::optional<LibplaceboRenderTargetDescriptor> ReserveDescriptor(
      const LibplaceboRenderTargetRequest& request);
  OpenGLLibplaceboRenderTargetApi m_api;
  uint64_t m_lastTargetGeneration{};
};
} // namespace KODI::VIDEO::LIBPLACEBO
