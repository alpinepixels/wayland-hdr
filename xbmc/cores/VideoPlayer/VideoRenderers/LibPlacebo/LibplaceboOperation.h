/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Common result vocabulary for internal standalone-renderer stages.
 *
 * This does not replace the public RendererSubmissionStatus boundary.
 */
enum class LibplaceboOperationStatus
{
  SUCCESS,
  RETRY_LATER,
  UNSUPPORTED,
  INVALID_REQUEST,
  STALE_CONTEXT,
  STALE_RESOURCE,
  STALE_TARGET,
  STALE_LAYOUT,
  STALE_SURFACE,
  PRESENTATION_REVOKED,
  BACKEND_OR_DEVICE_LOST,
  BACKEND_ERROR,
};

} // namespace KODI::VIDEO::LIBPLACEBO
