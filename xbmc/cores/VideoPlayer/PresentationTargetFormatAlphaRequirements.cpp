/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetFormatAlphaRequirements.h"

namespace KODI::VIDEO
{

bool PresentationTargetFormatAlphaRequirements::IsStructurallyValid() const
{
  return componentModel == PresentationTargetComponentModel::UNKNOWN ||
         componentModel == PresentationTargetComponentModel::RGB;
}

std::optional<PresentationTargetFormatAlphaRequirements>
BuildPresentationTargetFormatAlphaRequirements(const PresentationTargetOutputProjection& output)
{
  if (!output.IsValid())
    return std::nullopt;

  return PresentationTargetFormatAlphaRequirements{
      PresentationTargetComponentModel::RGB,
      PresentationTargetPrecisionRequirement::UNKNOWN,
      PresentationTargetAlphaRequirement::UNKNOWN};
}

} // namespace KODI::VIDEO
