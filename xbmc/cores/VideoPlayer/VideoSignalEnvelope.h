/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GuiCompositionAlphaBlend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace KODI::VIDEO
{
// Backend execution layers may provide a compact, opaque qualification for
// reconstruction behavior. Semantic policy consumes only the numeric gain
// and identity; it does not interpret backend filter configuration.
struct VideoReconstructionGainQualification
{
  double maximumGain{};
  uint64_t qualificationIdentity{};
  bool valid{false};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return valid && qualificationIdentity != 0 && std::isfinite(maximumGain) &&
           maximumGain >= 1.0;
  }

  friend bool operator==(const VideoReconstructionGainQualification&,
                         const VideoReconstructionGainQualification&) = default;
};

enum class LinearSignalEnvelopeProvenance
{
  UNKNOWN,
  PROVEN_BY_PRODUCER_CONTRACT,
  PROVEN_BY_COMPOSITION,
  EXPLICITLY_BOUNDED,
};

enum class LinearSignalEnvelopeUnit
{
  UNKNOWN,
  RELATIVE_TO_REFERENCE_WHITE,
};

enum class LinearSignalEnvelopeStatus
{
  VALID,
  UNKNOWN,
  INVALID_CONTRACT,
};

struct LinearSignalEnvelope
{
  GuiCompositionColorDomain domain;
  float minimumLinearComponent{};
  float maximumLinearComponent{};
  LinearSignalEnvelopeUnit unit{LinearSignalEnvelopeUnit::UNKNOWN};
  float sdrReferenceWhiteNits{};
  LinearSignalEnvelopeProvenance provenance{LinearSignalEnvelopeProvenance::UNKNOWN};
  uint64_t compositionGeneration{};

  [[nodiscard]] static constexpr LinearSignalEnvelope Unknown(
      GuiCompositionColorDomain domain = GuiCompositionColorDomain::Unknown(),
      uint64_t generation = 0)
  {
    return {domain, 0.0F, 0.0F, LinearSignalEnvelopeUnit::UNKNOWN, 0.0F,
            LinearSignalEnvelopeProvenance::UNKNOWN, generation};
  }

  [[nodiscard]] static constexpr LinearSignalEnvelope Proven(
      GuiCompositionColorDomain domain,
      float minimum,
      float maximum,
      float referenceWhiteNits,
      LinearSignalEnvelopeProvenance provenance,
      uint64_t generation)
  {
    return {domain, minimum, maximum, LinearSignalEnvelopeUnit::RELATIVE_TO_REFERENCE_WHITE,
            referenceWhiteNits, provenance, generation};
  }

  [[nodiscard]] bool IsKnown() const noexcept
  {
    return unit == LinearSignalEnvelopeUnit::RELATIVE_TO_REFERENCE_WHITE &&
           provenance != LinearSignalEnvelopeProvenance::UNKNOWN;
  }

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    if (!IsKnown())
      return unit == LinearSignalEnvelopeUnit::UNKNOWN &&
             provenance == LinearSignalEnvelopeProvenance::UNKNOWN &&
             domain.IsStructurallyValid();
    if (compositionGeneration == 0 || !domain.IsStructurallyValid() ||
        domain.model != GuiColorModel::RGB || domain.transfer != GuiColorTransfer::LINEAR)
      return false;
    return domain.qualification == GuiColorDomainQualification::QUALIFIED &&
           unit == LinearSignalEnvelopeUnit::RELATIVE_TO_REFERENCE_WHITE &&
           std::isfinite(minimumLinearComponent) && std::isfinite(maximumLinearComponent) &&
           minimumLinearComponent <= maximumLinearComponent &&
           std::isfinite(sdrReferenceWhiteNits) && sdrReferenceWhiteNits > 0.0F;
  }

  [[nodiscard]] bool IsAssociatedWith(uint64_t generation) const noexcept
  {
    return IsStructurallyValid() && compositionGeneration == generation;
  }

  friend bool operator==(const LinearSignalEnvelope&, const LinearSignalEnvelope&) = default;
};

struct LinearSignalBlendContract
{
  GuiCompositionColorDomain workingDomain;
  GuiBlendOperator operation{GuiBlendOperator::UNKNOWN};
  bool sourcePremultiplied{false};
  bool sourceRgbBoundByAlpha{false};
  float sourceAlphaMinimum{};
  float sourceAlphaMaximum{};
  uint64_t compositionGeneration{};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return workingDomain.IsStructurallyValid() &&
           workingDomain.qualification == GuiColorDomainQualification::QUALIFIED &&
           workingDomain.model == GuiColorModel::RGB &&
           workingDomain.transfer == GuiColorTransfer::LINEAR &&
           operation != GuiBlendOperator::UNKNOWN && sourceAlphaMinimum >= 0.0F &&
           sourceAlphaMaximum <= 1.0F && sourceAlphaMinimum <= sourceAlphaMaximum &&
           std::isfinite(sourceAlphaMinimum) && std::isfinite(sourceAlphaMaximum) &&
           compositionGeneration != 0;
  }
};

struct LinearSignalEnvelopeDerivation
{
  LinearSignalEnvelopeStatus status{LinearSignalEnvelopeStatus::INVALID_CONTRACT};
  LinearSignalEnvelope envelope;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return status == LinearSignalEnvelopeStatus::VALID && envelope.IsKnown();
  }
};

[[nodiscard]] inline LinearSignalEnvelopeDerivation DeriveCompositionSignalEnvelope(
    const LinearSignalEnvelope& destination,
    const LinearSignalEnvelope& source,
    const LinearSignalBlendContract& blend) noexcept
{
  if (!blend.IsStructurallyValid() || blend.operation != GuiBlendOperator::SOURCE_OVER ||
      !blend.sourcePremultiplied || !blend.sourceRgbBoundByAlpha ||
      !destination.IsStructurallyValid() || !source.IsStructurallyValid())
    return {LinearSignalEnvelopeStatus::INVALID_CONTRACT, {}};

  if (!destination.IsKnown() || !source.IsKnown())
    return {LinearSignalEnvelopeStatus::UNKNOWN,
            LinearSignalEnvelope::Unknown(blend.workingDomain, blend.compositionGeneration)};

  if (destination.domain != blend.workingDomain || source.domain != blend.workingDomain)
    return {LinearSignalEnvelopeStatus::INVALID_CONTRACT, {}};

  const float alpha0 = blend.sourceAlphaMinimum;
  const float alpha1 = blend.sourceAlphaMaximum;
  const float destinationMinimum = destination.minimumLinearComponent;
  const float destinationMaximum = destination.maximumLinearComponent;

  float minimum = 0.0F;
  float maximum = 0.0F;
  if (destinationMinimum >= 0.0F && source.minimumLinearComponent >= 0.0F)
  {
    minimum = 0.0F;
    const auto upperAt = [destinationMaximum, source](float alpha) {
      return source.maximumLinearComponent * alpha + destinationMaximum * (1.0F - alpha);
    };
    maximum = std::max(upperAt(alpha0), upperAt(alpha1));
  }
  else
  {
    const auto lowerAt = [source, destination](float alpha) {
      return source.minimumLinearComponent + destination.minimumLinearComponent * (1.0F - alpha);
    };
    const auto upperAt = [source, destination](float alpha) {
      return source.maximumLinearComponent + destination.maximumLinearComponent * (1.0F - alpha);
    };
    minimum = std::min(lowerAt(alpha0), lowerAt(alpha1));
    maximum = std::max(upperAt(alpha0), upperAt(alpha1));
  }

  return {LinearSignalEnvelopeStatus::VALID,
          LinearSignalEnvelope::Proven(blend.workingDomain, minimum, maximum,
                                       destination.sdrReferenceWhiteNits,
                                       LinearSignalEnvelopeProvenance::PROVEN_BY_COMPOSITION,
                                       blend.compositionGeneration)};
}
} // namespace KODI::VIDEO
