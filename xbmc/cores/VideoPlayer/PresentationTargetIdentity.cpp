/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetIdentity.h"

namespace KODI::VIDEO
{

bool PresentationTargetIdentity::IsValid() const
{
  return surface.IsValid() && drawable.IsValid() && output.IsValid() &&
         formatAlpha.IsStructurallyValid();
}

std::optional<PresentationTargetIdentity> BuildPresentationTargetIdentity(
    const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
    const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable,
    const PresentationTargetOutputProjection& output,
    const PresentationTargetFormatAlphaRequirements& formatAlpha)
{
  if (!surface || !drawable)
    return std::nullopt;

  PresentationTargetIdentity identity{*surface, *drawable, output, formatAlpha};
  if (!identity.IsValid())
    return std::nullopt;

  return identity;
}

PresentationTargetIdentityTransition ClassifyPresentationTargetIdentityTransition(
    const std::optional<PresentationTargetIdentity>& previous,
    const std::optional<PresentationTargetIdentity>& candidate)
{
  if (!previous && !candidate)
    return PresentationTargetIdentityTransition::UNCHANGED;
  if (!previous && candidate)
    return PresentationTargetIdentityTransition::BECAME_AVAILABLE;
  if (previous && !candidate)
    return PresentationTargetIdentityTransition::BECAME_UNAVAILABLE;
  return *previous == *candidate ? PresentationTargetIdentityTransition::UNCHANGED
                                 : PresentationTargetIdentityTransition::REPLACED;
}

bool RequiresFreshPresentationTargetGeneration(
    const std::optional<PresentationTargetIdentity>& previous,
    const std::optional<PresentationTargetIdentity>& candidate)
{
  const auto transition = ClassifyPresentationTargetIdentityTransition(previous, candidate);
  return transition == PresentationTargetIdentityTransition::BECAME_AVAILABLE ||
         transition == PresentationTargetIdentityTransition::REPLACED;
}

} // namespace KODI::VIDEO
