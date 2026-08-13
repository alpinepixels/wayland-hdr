/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Resolution of exact backend physical-completion evidence. */
enum class RendererCompletionState
{
  INVALID,
  PENDING,
  COMPLETE,
  STALE_CONTEXT,
  FAILED,
};

/*!\brief Backend-neutral completion evidence identity.
 *
 * The backend owns any concrete fence/timeline object. This value carries only
 * its externally-supplied generation and exact execution-context identity, so
 * generic renderer ownership cannot mistake gpu-idle for completion of a
 * resource generation.
 */
struct RendererCompletionToken
{
  GraphicsExecutionContextIdentity executionContext;
  uint64_t resourceLifetimeGeneration{};
  RendererCompletionState state{RendererCompletionState::INVALID};

  [[nodiscard]] bool IsValid() const
  {
    return executionContext.IsValid() && resourceLifetimeGeneration != 0 &&
           state != RendererCompletionState::INVALID;
  }

  [[nodiscard]] bool IsExactFor(const GraphicsExecutionContextIdentity& context,
                                uint64_t generation) const
  {
    return IsValid() && executionContext == context && resourceLifetimeGeneration == generation;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
