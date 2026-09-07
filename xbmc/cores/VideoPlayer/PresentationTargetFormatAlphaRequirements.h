/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationTargetOutputProjection.h"

#include <optional>

namespace KODI::VIDEO
{

enum class PresentationTargetComponentModel
{
  UNKNOWN,
  RGB,
};

enum class PresentationTargetPrecisionRequirement
{
  UNKNOWN,
};

enum class PresentationTargetAlphaRequirement
{
  UNKNOWN,
  REQUIRED,
  NOT_REQUIRED,
};

//! Backend-neutral storage requirements for a future presentation target.
struct PresentationTargetFormatAlphaRequirements
{
  PresentationTargetComponentModel componentModel{PresentationTargetComponentModel::UNKNOWN};
  PresentationTargetPrecisionRequirement precision{
      PresentationTargetPrecisionRequirement::UNKNOWN};
  PresentationTargetAlphaRequirement alpha{PresentationTargetAlphaRequirement::UNKNOWN};

  [[nodiscard]] bool IsStructurallyValid() const;
  bool operator==(const PresentationTargetFormatAlphaRequirements&) const = default;
};

[[nodiscard]] std::optional<PresentationTargetFormatAlphaRequirements>
BuildPresentationTargetFormatAlphaRequirements(
    const PresentationTargetOutputProjection& output);

} // namespace KODI::VIDEO
