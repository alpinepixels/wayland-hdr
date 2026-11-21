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
  // Synchronous CPU graph transaction contention. Unlike RETRY_LATER this
  // does not describe capacity or an incomplete submitted GPU operation.
  CPU_BUSY,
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
  UNSUPPORTED_SOURCE_RESOURCE,
  MALFORMED_EXTERNAL_DESCRIPTOR,
  UNSUPPORTED_EXTERNAL_FOURCC,
  UNSUPPORTED_EXTERNAL_MODIFIER,
  UNSUPPORTED_EXTERNAL_TOPOLOGY,
  INCOMPATIBLE_EXTERNAL_DEVICE_DOMAIN,
  EXTERNAL_IMPORT_UNAVAILABLE,
  EXTERNAL_EXPORT_FAILED,
  EXTERNAL_SYNC_FAILED,
  EXTERNAL_TEXTURE_IMPORT_FAILED,
};

} // namespace KODI::VIDEO::LIBPLACEBO
