/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboImportedResource.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"

#include <libplacebo/renderer.h>

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

enum class LibplaceboSourceFrameDescriptionStatus
{
  SUCCESS,
  INVALID_SOURCE_COLOR,
  INVALID_DYNAMIC_METADATA,
  INVALID_DOLBY_VISION,
  INVALID_CROP,
  INVALID_LAYOUT,
};

/*! Address-stable, call-scoped backing for pl_frame description pointers.
 *
 * It deliberately owns description values only. In particular, it owns no
 * pl_tex, decoded buffer, RPU byte payload, renderer slot or backend object.
 */
struct LibplaceboFrameDescriptionBacking
{
  std::optional<pl_dovi_metadata> dolbyVision;
};

/*! Populate only source-description facts in a transient pl_frame.
 *
 * This helper consumes no output/target policy. HDR10+ source values are
 * copied into pl_hdr_metadata when S08.2 policy has requested processing;
 * S08.3 attaches Dolby Vision separately because it needs pointer-backed
 * call-scoped storage.
 */
[[nodiscard]] LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboSourceFrameDescription(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    const LibplaceboImportedResourceLayout& importedLayout,
    pl_frame& frame,
    const char** rejectionPredicate = nullptr);

// S08 DIRECT preserves source and target signal facts without constructing a
// fake processor request. Dynamic HDR10+/Dolby Vision processing remains a
// PROCESS-only operation.
[[nodiscard]] LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboDirectSourceFrameDescription(
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization,
    const LibplaceboImportedResourceLayout& importedLayout,
    pl_frame& frame,
    const char** rejectionPredicate = nullptr);

/*! Attach a policy-authorized, fully represented Dolby Vision reshape.
 *
 * This is deliberately separate from the S04 source facts: it must only run
 * for a qualified REQUIRED/OPTIONAL_APPLY request. The request-owned parsed
 * values are copied into backing; no decoder-owned RPU data is retained.
 */
[[nodiscard]] LibplaceboSourceFrameDescriptionStatus PopulateLibplaceboDolbyVisionDescription(
    const KODI::VIDEO::VideoColorRenderRequest& request,
    LibplaceboFrameDescriptionBacking& backing,
    pl_frame& frame);

[[nodiscard]] LibplaceboSourceFrameDescriptionStatus
PopulateLibplaceboEnhancementLayerDescription(const LibplaceboImportedResourceLayout& importedLayout,
                                              pl_frame& frame);

} // namespace KODI::VIDEO::LIBPLACEBO
