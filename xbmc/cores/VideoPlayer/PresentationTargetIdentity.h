/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationTargetFormatAlphaRequirements.h"
#include "windowing/PresentationGeometry.h"
#include "windowing/PresentationSurfaceIdentity.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{

//! The neutral facts that define one common presentation-target candidate.
struct PresentationTargetIdentity
{
  KODI::WINDOWING::PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;
  PresentationTargetOutputProjection output;
  PresentationTargetFormatAlphaRequirements formatAlpha;

  [[nodiscard]] bool IsValid() const;
  bool operator==(const PresentationTargetIdentity&) const = default;
};

//! Monotonic publication identity for successive common presentation targets.
struct PresentationTargetGeneration
{
  std::uint64_t value{0};

  [[nodiscard]] bool IsValid() const { return value != 0; }
  bool operator==(const PresentationTargetGeneration&) const = default;
};

enum class PresentationTargetIdentityTransition
{
  UNCHANGED,
  REPLACED,
  BECAME_AVAILABLE,
  BECAME_UNAVAILABLE,
};

[[nodiscard]] std::optional<PresentationTargetIdentity> BuildPresentationTargetIdentity(
    const std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>& surface,
    const std::optional<KODI::WINDOWING::PresentationDrawableGeneration>& drawable,
    const PresentationTargetOutputProjection& output,
    const PresentationTargetFormatAlphaRequirements& formatAlpha);

[[nodiscard]] PresentationTargetIdentityTransition ClassifyPresentationTargetIdentityTransition(
    const std::optional<PresentationTargetIdentity>& previous,
    const std::optional<PresentationTargetIdentity>& candidate);

//! A future owner allocates a fresh generation for available replacements.
[[nodiscard]] bool RequiresFreshPresentationTargetGeneration(
    const std::optional<PresentationTargetIdentity>& previous,
    const std::optional<PresentationTargetIdentity>& candidate);

} // namespace KODI::VIDEO
