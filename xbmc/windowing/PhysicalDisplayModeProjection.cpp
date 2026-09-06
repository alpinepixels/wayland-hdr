/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PhysicalDisplayModeProjection.h"

namespace KODI
{
namespace WINDOWING
{

PhysicalDisplayModeResolutionProjection ProjectPhysicalDisplayMode(
    const PhysicalDisplayMode& mode)
{
  return {mode.pixelExtent, static_cast<float>(mode.refreshMilliHz) / 1000.0f};
}

} // namespace WINDOWING
} // namespace KODI
