/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

enum class RenderFlushReason
{
  TIMELINE_INVALIDATION,
  RECONFIGURE,
  SHUTDOWN,
};

/*! \brief Typed renderer flush contract.
 *
 * RenderManager owns logical slot lifetime; the renderer owns physical resources.
 * Every request retires old logical presentations. Timeline invalidation may retain
 * reusable allocation, but that permission never preserves a logical generation.
 * A retiring slot becomes free only after generation-qualified backend completion.
 * Shutdown additionally closes admission before producer threads and the renderer
 * reach their terminal destruction boundary.
 */
struct RenderFlushRequest
{
  RenderFlushReason reason{RenderFlushReason::TIMELINE_INVALIDATION};

  constexpr bool AllowsBufferReuse() const
  {
    return reason == RenderFlushReason::TIMELINE_INVALIDATION;
  }
};
