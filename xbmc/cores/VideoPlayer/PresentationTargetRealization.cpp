/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetRealization.h"

namespace KODI::VIDEO
{

bool IsPresentationTargetUseBootstrapRecoverable(
    PresentationTargetUseQualification qualification)
{
  switch (qualification)
  {
    case PresentationTargetUseQualification::TARGET_NOT_ACTIVE:
    case PresentationTargetUseQualification::TARGET_CLOSED:
    case PresentationTargetUseQualification::REALIZATION_UNKNOWN:
    case PresentationTargetUseQualification::REALIZATION_NOT_READY:
      return true;
    case PresentationTargetUseQualification::AUTHORIZED:
    case PresentationTargetUseQualification::LEGACY_COMPATIBILITY:
    case PresentationTargetUseQualification::FRAME_NOT_CURRENT:
    case PresentationTargetUseQualification::STALE_TARGET:
    case PresentationTargetUseQualification::STALE_RENDERER:
    case PresentationTargetUseQualification::STALE_REALIZATION:
      return false;
  }
  return false;
}

bool QualifyDisplacedPresentationTargetRealizationTerminality(
    const DisplacedPresentationTargetRealizationRetirementResult& result,
    const PresentationTargetGeneration& targetGeneration,
    const PresentationTargetIdentity& targetIdentity,
    uint64_t rendererExecutionGeneration)
{
  if (result.status != DisplacedPresentationTargetRealizationTerminalityStatus::TERMINAL ||
      !result.terminality || !result.terminality->IsStructurallyValid())
    return false;
  return result.terminality->targetGeneration == targetGeneration &&
         result.terminality->targetIdentity == targetIdentity &&
         result.terminality->rendererExecutionGeneration == rendererExecutionGeneration;
}

PresentationTargetUseQualification QualifyPresentationTargetUse(
    const PresentationTargetCoordinatorSnapshot& target,
    const std::optional<PresentationTargetUseCorrelation>& existing,
    const PresentationTargetRealizationParticipantObservation& participant,
    uint64_t rendererExecutionGeneration)
{
  if (!participant.IsParticipating())
    return PresentationTargetUseQualification::LEGACY_COMPATIBILITY;
  if (!participant.current || participant.rendererExecutionGeneration == 0 ||
      participant.rendererExecutionGeneration != rendererExecutionGeneration)
    return PresentationTargetUseQualification::STALE_RENDERER;
  if (!target.active)
    return PresentationTargetUseQualification::TARGET_NOT_ACTIVE;
  if (!target.active->AdmitsNewUse())
    return PresentationTargetUseQualification::TARGET_CLOSED;

  const PresentationTargetUseCorrelation activeCorrelation{
      target.active->generation, target.active->identity};
  if (existing && *existing != activeCorrelation)
    return PresentationTargetUseQualification::STALE_TARGET;
  if (!participant.realization)
    return PresentationTargetUseQualification::REALIZATION_UNKNOWN;

  const auto& realization = *participant.realization;
  if (realization.binding.targetGeneration != target.active->generation ||
      realization.binding.targetIdentity != target.active->identity || !realization.current)
    return PresentationTargetUseQualification::STALE_REALIZATION;
  if (realization.lifecycle != PresentationTargetRealizationLifecycle::READY)
    return PresentationTargetUseQualification::REALIZATION_NOT_READY;
  return PresentationTargetUseQualification::AUTHORIZED;
}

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
