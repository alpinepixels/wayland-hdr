/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

#include <cmath>
#include <cstdint>
#include <optional>

namespace KODI
{
namespace WINDOWING
{

struct PresentationGeneration
{
  std::uint64_t value{0};

  [[nodiscard]] bool IsValid() const { return value != 0; }
  bool operator==(const PresentationGeneration&) const = default;
};

struct PresentationDrawableGeneration
{
  std::uint64_t value{0};

  [[nodiscard]] bool IsValid() const { return value != 0; }
  bool operator==(const PresentationDrawableGeneration&) const = default;
};

//! Logical/configured surface geometry and the exact physical drawable extent.
struct PresentationGeometry
{
  CSizeInt configuredExtent;
  CSizeInt logicalSurfaceExtent;
  CSizeInt drawableExtent;
  double scale{1.0};
  std::optional<PresentationGeneration> generation;
  std::optional<PresentationDrawableGeneration> drawableGeneration;

  [[nodiscard]] bool IsValid() const
  {
    return configuredExtent.Width() > 0 && configuredExtent.Height() > 0 &&
           logicalSurfaceExtent.Width() > 0 && logicalSurfaceExtent.Height() > 0 &&
           drawableExtent.Width() > 0 && drawableExtent.Height() > 0 && std::isfinite(scale) &&
           scale > 0.0;
  }

  bool operator==(const PresentationGeometry&) const = default;
};

//! Compare semantic geometry while excluding its observation generation.
[[nodiscard]] inline bool SamePresentationGeometryPayload(const PresentationGeometry& left,
                                                          const PresentationGeometry& right)
{
  return left.configuredExtent == right.configuredExtent &&
         left.logicalSurfaceExtent == right.logicalSurfaceExtent &&
         left.drawableExtent == right.drawableExtent && left.scale == right.scale;
}

} // namespace WINDOWING
} // namespace KODI
