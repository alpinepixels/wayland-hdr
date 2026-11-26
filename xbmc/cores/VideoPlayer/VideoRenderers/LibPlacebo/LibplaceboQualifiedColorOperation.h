/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/QualifiedColorOperation.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!
 * \brief Classify a colour request into exactly one catalogue operation, or none.
 *
 * Built only from the shared S06/S081-S084 contracts, so a request is classified exactly when one
 * of them admits it. Admitting the operation is still the executor's decision, including any
 * executor-specific requirement such as Vulkan's HDR10 signal containment: see
 * QualifiedColorOperationSet.
 */
[[nodiscard]] std::optional<KODI::VIDEO::QualifiedColorOperation> ClassifyQualifiedColorOperation(
    const KODI::VIDEO::VideoColorRenderRequest& request);


/*!
 * \brief The whole catalogue: every operation the shared contracts define.
 *
 * The standalone libplacebo executor executes whatever the contracts admit. Peak detection is
 * part of the HDR10 operations only, and only when the backend runs it.
 */
[[nodiscard]] KODI::VIDEO::QualifiedColorOperationSet LibplaceboCatalogueOperations(
    bool peakDetection);

} // namespace KODI::VIDEO::LIBPLACEBO
