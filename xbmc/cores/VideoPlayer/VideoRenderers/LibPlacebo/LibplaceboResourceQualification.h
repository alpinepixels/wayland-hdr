/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "../RendererCapabilitySnapshot.h"
#include "LibplaceboBackend.h"

#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

struct LibplaceboResourceQualificationRequest
{
  pl_fmt format{};
  pl_fmt_caps requiredCaps{};
  uint32_t width{};
  uint32_t height{};

  [[nodiscard]] bool IsWellFormed() const noexcept
  {
    return format != nullptr && width != 0 && height != 0;
  }
};

struct LibplaceboResourceQualificationApi
{
  bool (*isGpuFailed)(pl_gpu){pl_gpu_is_failed};
};

[[nodiscard]] std::optional<RendererOperationQualification>
QualifyLibplaceboResourceOperation(
    const LibplaceboBackendSnapshot& backend,
    const LibplaceboResourceQualificationRequest& request,
    const LibplaceboResourceQualificationApi& api = {});

} // namespace KODI::VIDEO::LIBPLACEBO
