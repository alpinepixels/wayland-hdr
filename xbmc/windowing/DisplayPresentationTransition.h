/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DisplayOutput.h"
#include "PresentationGeometry.h"

#include <optional>

namespace KODI
{
namespace WINDOWING
{

enum class ObservationTransition
{
  UNCHANGED,
  CHANGED,
  BECAME_AVAILABLE,
  BECAME_UNAVAILABLE,
};

struct DisplayPresentationTransition
{
  ObservationTransition physicalMode{ObservationTransition::UNCHANGED};
  ObservationTransition presentationGeometry{ObservationTransition::UNCHANGED};
  bool fullscreenChanged{false};
};

[[nodiscard]] inline ObservationTransition ClassifyPhysicalModeTransition(
    const std::optional<PhysicalDisplayMode>& previous,
    const std::optional<PhysicalDisplayMode>& current)
{
  if (!previous && !current)
    return ObservationTransition::UNCHANGED;
  if (!previous)
    return ObservationTransition::BECAME_AVAILABLE;
  if (!current)
    return ObservationTransition::BECAME_UNAVAILABLE;
  return previous->Equivalent(*current) ? ObservationTransition::UNCHANGED
                                        : ObservationTransition::CHANGED;
}

[[nodiscard]] inline ObservationTransition ClassifyPresentationGeometryTransition(
    const std::optional<PresentationGeometry>& previous,
    const std::optional<PresentationGeometry>& current)
{
  if (!previous && !current)
    return ObservationTransition::UNCHANGED;
  if (!previous)
    return ObservationTransition::BECAME_AVAILABLE;
  if (!current)
    return ObservationTransition::BECAME_UNAVAILABLE;
  return SamePresentationGeometryPayload(*previous, *current)
             ? ObservationTransition::UNCHANGED
             : ObservationTransition::CHANGED;
}

[[nodiscard]] inline DisplayPresentationTransition ClassifyDisplayPresentationTransition(
    const std::optional<PhysicalDisplayMode>& previousMode,
    const std::optional<PhysicalDisplayMode>& currentMode,
    const std::optional<PresentationGeometry>& previousGeometry,
    const std::optional<PresentationGeometry>& currentGeometry,
    bool previousFullscreen,
    bool currentFullscreen)
{
  return {ClassifyPhysicalModeTransition(previousMode, currentMode),
          ClassifyPresentationGeometryTransition(previousGeometry, currentGeometry),
          previousFullscreen != currentFullscreen};
}

} // namespace WINDOWING
} // namespace KODI
