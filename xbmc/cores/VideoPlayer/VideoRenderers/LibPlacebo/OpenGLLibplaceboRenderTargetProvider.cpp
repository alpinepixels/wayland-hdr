/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "OpenGLLibplaceboRenderTargetProvider.h"

#include <limits>
namespace KODI::VIDEO::LIBPLACEBO
{
COpenGLLibplaceboRenderTargetProvider::COpenGLLibplaceboRenderTargetProvider(
    OpenGLLibplaceboRenderTargetApi api)
  : m_api(api)
{
}
LibplaceboRenderTargetAdmission COpenGLLibplaceboRenderTargetProvider::CanProvide(
    const LibplaceboBackendSnapshot& backend, const LibplaceboRenderTargetRequest& request) const
{
  if (!request.IsStructurallyValid())
    return LibplaceboRenderTargetAdmission::INVALID_DESCRIPTOR;
  if (!backend.IsReady() ||
      backend.executionDomain.kind != LibplaceboExecutionDomainKind::CONTEXT_AFFINE)
    return LibplaceboRenderTargetAdmission::UNSUPPORTED_CONTEXT;
  if (backend.executionContext != request.executionContext)
    return LibplaceboRenderTargetAdmission::STALE_CONTEXT;
  if (request.format != LibplaceboRenderTargetFormat::FLOAT_RGBA_16)
    return LibplaceboRenderTargetAdmission::UNSUPPORTED_FORMAT;
  return m_api.findFormat && m_api.createTexture && m_api.destroyTexture
             ? LibplaceboRenderTargetAdmission::ACCEPTED
             : LibplaceboRenderTargetAdmission::UNAVAILABLE;
}
LibplaceboRenderTargetResult COpenGLLibplaceboRenderTargetProvider::Create(
    const LibplaceboBackendSnapshot& backend, const LibplaceboRenderTargetRequest& request)
{
  const auto admission = CanProvide(backend, request);
  if (admission != LibplaceboRenderTargetAdmission::ACCEPTED)
    return {admission == LibplaceboRenderTargetAdmission::STALE_CONTEXT
                ? LibplaceboRenderTargetStatus::STALE_CONTEXT
            : admission == LibplaceboRenderTargetAdmission::INVALID_DESCRIPTOR
                ? LibplaceboRenderTargetStatus::INVALID_STATE
            : admission == LibplaceboRenderTargetAdmission::UNSUPPORTED_FORMAT
                ? LibplaceboRenderTargetStatus::UNSUPPORTED
                : LibplaceboRenderTargetStatus::UNAVAILABLE,
            {}};
  const auto descriptor = ReserveDescriptor(request);
  if (!descriptor)
    return {LibplaceboRenderTargetStatus::UNAVAILABLE, {}};
  const pl_fmt format =
      // Exactly the admitted FLOAT_RGBA_16 contract: 16-bit float host components. A wider
      // format would fail the target's own texture-compatibility check.
      m_api.findFormat(backend.gpu, PL_FMT_FLOAT, 4, 16, 16,
                       static_cast<pl_fmt_caps>(PL_FMT_CAP_RENDERABLE | PL_FMT_CAP_SAMPLEABLE));
  if (!format)
    return {LibplaceboRenderTargetStatus::UNSUPPORTED, {}};
  pl_tex_params params{};
  params.w = static_cast<int>(descriptor->width);
  params.h = static_cast<int>(descriptor->height);
  params.format = format;
  params.sampleable = true;
  params.renderable = true;
  pl_tex texture = m_api.createTexture(backend.gpu, &params);
  if (!texture)
    return {LibplaceboRenderTargetStatus::UNAVAILABLE, {}};
  if (backend.executionContext != descriptor->identity.executionContext)
  {
    m_api.destroyTexture(backend.gpu, &texture);
    return {LibplaceboRenderTargetStatus::STALE_CONTEXT, {}};
  }
  return {LibplaceboRenderTargetStatus::SUCCESS,
          std::unique_ptr<LibplaceboRenderTargetResource>(
              new LibplaceboRenderTargetResource(*descriptor, texture))};
}

LibplaceboRenderTargetStatus COpenGLLibplaceboRenderTargetProvider::Retire(
    LibplaceboRenderTargetResource& target, const LibplaceboBackendSnapshot& backend) const
{
  const auto request = target.RequestRetirement();
  if (request != LibplaceboRenderTargetStatus::SUCCESS &&
      request != LibplaceboRenderTargetStatus::PENDING_BORROW)
  {
    return request;
  }
  return target.Retire(backend, m_api.destroyTexture);
}

std::optional<LibplaceboRenderTargetDescriptor> COpenGLLibplaceboRenderTargetProvider::
    ReserveDescriptor(const LibplaceboRenderTargetRequest& request)
{
  if (m_lastTargetGeneration == std::numeric_limits<uint64_t>::max())
    return std::nullopt;

  const uint64_t generation = ++m_lastTargetGeneration;
  return LibplaceboRenderTargetDescriptor{
      {{request.executionContext.backendType, request.executionContext.physicalDevice,
        request.executionContext.contextGeneration},
       generation},
      request.width,
      request.height,
      request.format};
}
} // namespace KODI::VIDEO::LIBPLACEBO
