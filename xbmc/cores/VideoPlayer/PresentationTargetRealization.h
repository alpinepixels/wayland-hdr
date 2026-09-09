/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationTargetCoordinator.h"
#include "rendering/GraphicsRenderTargetIdentity.h"

#include <optional>
#include <vector>

namespace KODI::VIDEO
{

//! Immutable correlation between one common target generation and one B3 realization.
struct PresentationTargetRealizationBinding
{
  PresentationTargetGeneration targetGeneration;
  PresentationTargetIdentity targetIdentity;
  KODI::RENDERING::GraphicsRenderTargetIdentity realizationIdentity;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return targetGeneration.IsValid() && targetIdentity.IsValid() &&
           realizationIdentity.IsValid();
  }

  bool operator==(const PresentationTargetRealizationBinding&) const = default;
  bool operator!=(const PresentationTargetRealizationBinding&) const = default;
};

enum class PresentationTargetRealizationLifecycle
{
  UNKNOWN,
  PREPARING,
  READY,
  RETIRING,
  TERMINAL,
};

struct PresentationTargetRealizationObservation
{
  PresentationTargetRealizationBinding binding;
  PresentationTargetRealizationLifecycle lifecycle{
      PresentationTargetRealizationLifecycle::UNKNOWN};
  bool current{};

  [[nodiscard]] bool IsStructurallyValid() const { return binding.IsStructurallyValid(); }
};

enum class PresentationTargetRealizationQualification
{
  READY,
  NOT_READY,
  STALE_TARGET_GENERATION,
  STALE_TARGET_IDENTITY,
  STALE_REALIZATION,
  INVALID,
};

enum class PresentationTargetRealizationRetirementRequestResult
{
  NOT_PARTICIPATING,
  REQUESTED,
  ALREADY_REQUESTED,
  INVALID_REQUEST,
  STALE_TARGET,
};

enum class DisplacedPresentationTargetRealizationTerminalityStatus
{
  NOT_PARTICIPATING,
  TERMINAL,
  RETRY_LATER,
  CONTAINED,
  STALE,
  BACKEND_ERROR,
};

struct DisplacedPresentationTargetRealizationTerminality
{
  PresentationTargetGeneration targetGeneration;
  PresentationTargetIdentity targetIdentity;
  uint64_t rendererExecutionGeneration{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return targetGeneration.IsValid() && targetIdentity.IsValid() &&
           rendererExecutionGeneration != 0;
  }
};

// Bounded RenderManager-owned record that an exact renderer execution
// lifetime realized one common PresentationTarget. This is provenance only;
// terminality is carried separately above.
struct PresentationTargetRealizationParticipantProvenance
{
  PresentationTargetGeneration targetGeneration;
  PresentationTargetIdentity targetIdentity;
  uint64_t rendererExecutionGeneration{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return targetGeneration.IsValid() && targetIdentity.IsValid() &&
           rendererExecutionGeneration != 0;
  }
};

struct DisplacedPresentationTargetRealizationRetirementResult
{
  DisplacedPresentationTargetRealizationTerminalityStatus status{
      DisplacedPresentationTargetRealizationTerminalityStatus::NOT_PARTICIPATING};
  std::optional<DisplacedPresentationTargetRealizationTerminality> terminality;
};

[[nodiscard]] bool QualifyDisplacedPresentationTargetRealizationTerminality(
    const DisplacedPresentationTargetRealizationRetirementResult& result,
    const PresentationTargetGeneration& targetGeneration,
    const PresentationTargetIdentity& targetIdentity,
    uint64_t rendererExecutionGeneration);

struct PresentationTargetRealizationRetirementObservation
{
  PresentationTargetGeneration targetGeneration;
  PresentationTargetIdentity targetIdentity;
  // This is a bounded caller-owned snapshot, not realization history. It must
  // include every realization that can still retain the target generation.
  std::vector<PresentationTargetRealizationObservation> realizations;
};

enum class PresentationTargetRealizationParticipation
{
  NOT_PARTICIPATING,
  PARTICIPATING,
};

// Copied renderer evidence only. It does not authorize target activation or
// frame use.
struct PresentationTargetRealizationParticipantObservation
{
  PresentationTargetRealizationParticipation participation{
      PresentationTargetRealizationParticipation::NOT_PARTICIPATING};
  std::optional<PresentationTargetRealizationObservation> realization;
  std::optional<PresentationTargetRealizationRetirementObservation> retirement;
  // Exact backend realization identity observed by the participant. This is
  // evidence only; the common target generation and identity remain owned by
  // PresentationTargetCoordinator.
  std::optional<KODI::RENDERING::GraphicsRenderTargetIdentity> realizationIdentity;
  uint64_t rendererExecutionGeneration{};
  bool current{};

  [[nodiscard]] bool IsParticipating() const
  {
    return participation == PresentationTargetRealizationParticipation::PARTICIPATING;
  }
};

enum class PresentationTargetUseQualification
{
  AUTHORIZED,
  LEGACY_COMPATIBILITY,
  FRAME_NOT_CURRENT,
  TARGET_NOT_ACTIVE,
  TARGET_CLOSED,
  STALE_TARGET,
  STALE_RENDERER,
  REALIZATION_UNKNOWN,
  REALIZATION_NOT_READY,
  STALE_REALIZATION,
};

[[nodiscard]] bool IsPresentationTargetUseBootstrapRecoverable(
    PresentationTargetUseQualification qualification);

[[nodiscard]] PresentationTargetUseQualification QualifyPresentationTargetUse(
    const PresentationTargetCoordinatorSnapshot& target,
    const std::optional<PresentationTargetUseCorrelation>& existing,
    const PresentationTargetRealizationParticipantObservation& participant,
    uint64_t rendererExecutionGeneration);

[[nodiscard]] PresentationTargetRealizationQualification QualifyPresentationTargetRealization(
    const PresentationTargetGeneration& targetGeneration,
    const PresentationTargetIdentity& targetIdentity,
    const std::optional<PresentationTargetRealizationBinding>& currentBinding,
    const PresentationTargetRealizationObservation& observation);

[[nodiscard]] bool QualifyPresentationTargetRealizationRetirement(
    const PresentationTargetRealizationRetirementObservation& observation);

} // namespace KODI::VIDEO
