/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboOperation.h"
#include "LibplaceboRenderTarget.h"
#include "LibplaceboExecutionDomain.h"
#include "RendererCompletion.h"

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Graphics presentation request, deliberately separate from output authority. */
struct LibplaceboPresentationRequest
{
  RendererWorkIdentity work;
  LibplaceboRenderTargetIdentity target;
  LibplaceboExecutionDomain executionDomain;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return work.IsValid() && target.IsValid() && executionDomain.IsValid();
  }
};

struct LibplaceboPresentationResult
{
  RendererWorkIdentity work;
  LibplaceboOperationStatus status{LibplaceboOperationStatus::BACKEND_ERROR};
  std::optional<RendererCompletionToken> completion;
};

/*!\brief Backend-neutral graphics presentation boundary.
 *
 * This does not signal Wayland, choose HDR output or own active-output policy.
 */
class ILibplaceboPresenter
{
public:
  virtual ~ILibplaceboPresenter() = default;

  [[nodiscard]] virtual LibplaceboPresentationResult Present(
      const LibplaceboPresentationRequest& request) = 0;
};

} // namespace KODI::VIDEO::LIBPLACEBO
