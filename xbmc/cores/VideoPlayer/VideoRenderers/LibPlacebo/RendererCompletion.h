/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "RendererWork.h"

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
 * its externally-supplied exact work identity and execution-context identity,
 * so generic renderer ownership cannot mistake gpu-idle for completion of a
 * contributing-resource lifetime.
 */
struct RendererCompletionToken
{
  GraphicsExecutionContextIdentity executionContext;
  RendererWorkIdentity work;
  RendererCompletionState state{RendererCompletionState::INVALID};

  [[nodiscard]] bool IsValid() const
  {
    return executionContext.IsValid() && work.IsValid() && state != RendererCompletionState::INVALID;
  }

  [[nodiscard]] bool IsExactFor(const GraphicsExecutionContextIdentity& context,
                                const RendererWorkIdentity& identity) const
  {
    return IsValid() && executionContext == context && work == identity;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
