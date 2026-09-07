/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationTargetCoordinator.h"
#include "VideoRenderers/LibPlacebo/LibplaceboRenderTarget.h"

#include <optional>
#include <vector>

namespace KODI::VIDEO
{

//! Immutable correlation between one common target generation and one B3 realization.
struct PresentationTargetRealizationBinding
{
  PresentationTargetGeneration targetGeneration;
  PresentationTargetIdentity targetIdentity;
  LIBPLACEBO::LibplaceboRenderTargetIdentity realizationIdentity;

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

struct PresentationTargetRealizationRetirementObservation
{
  PresentationTargetGeneration targetGeneration;
  PresentationTargetIdentity targetIdentity;
  // This is a bounded caller-owned snapshot, not realization history. It must
  // include every realization that can still retain the target generation.
  std::vector<PresentationTargetRealizationObservation> realizations;
};

[[nodiscard]] PresentationTargetRealizationQualification QualifyPresentationTargetRealization(
    const PresentationTargetGeneration& targetGeneration,
    const PresentationTargetIdentity& targetIdentity,
    const std::optional<PresentationTargetRealizationBinding>& currentBinding,
    const PresentationTargetRealizationObservation& observation);

[[nodiscard]] bool QualifyPresentationTargetRealizationRetirement(
    const PresentationTargetRealizationRetirementObservation& observation);

} // namespace KODI::VIDEO
