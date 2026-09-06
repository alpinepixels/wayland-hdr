/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "windowing/PresentationGeometry.h"

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

//! Compare only the live presentation payload, excluding generation identity.
[[nodiscard]] inline bool SamePresentationGeometryPayload(const PresentationGeometry& left,
                                                          const PresentationGeometry& right)
{
  return left.configuredExtent == right.configuredExtent &&
         left.logicalSurfaceExtent == right.logicalSurfaceExtent &&
         left.drawableExtent == right.drawableExtent && left.scale == right.scale;
}

} // namespace WAYLAND
} // namespace WINDOWING
} // namespace KODI
