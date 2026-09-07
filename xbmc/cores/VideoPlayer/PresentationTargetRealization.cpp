/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetRealization.h"

namespace KODI::VIDEO
{

PresentationTargetRealizationQualification QualifyPresentationTargetRealization(
    const PresentationTargetGeneration& targetGeneration,
    const PresentationTargetIdentity& targetIdentity,
    const std::optional<PresentationTargetRealizationBinding>& currentBinding,
    const PresentationTargetRealizationObservation& observation)
{
  if (!targetGeneration.IsValid() || !targetIdentity.IsValid() ||
      !observation.IsStructurallyValid())
    return PresentationTargetRealizationQualification::INVALID;
  if (observation.binding.targetGeneration != targetGeneration)
    return PresentationTargetRealizationQualification::STALE_TARGET_GENERATION;
  if (observation.binding.targetIdentity != targetIdentity)
    return PresentationTargetRealizationQualification::STALE_TARGET_IDENTITY;
  if (!currentBinding || *currentBinding != observation.binding || !observation.current)
    return PresentationTargetRealizationQualification::STALE_REALIZATION;
  if (observation.lifecycle != PresentationTargetRealizationLifecycle::READY)
    return PresentationTargetRealizationQualification::NOT_READY;
  return PresentationTargetRealizationQualification::READY;
}

bool QualifyPresentationTargetRealizationRetirement(
    const PresentationTargetRealizationRetirementObservation& observation)
{
  if (!observation.targetGeneration.IsValid() || !observation.targetIdentity.IsValid() ||
      observation.realizations.empty())
    return false;

  for (const auto& realization : observation.realizations)
  {
    if (!realization.IsStructurallyValid() ||
        realization.binding.targetGeneration != observation.targetGeneration ||
        realization.binding.targetIdentity != observation.targetIdentity ||
        realization.lifecycle != PresentationTargetRealizationLifecycle::TERMINAL)
      return false;
  }
  return true;
}

} // namespace KODI::VIDEO
