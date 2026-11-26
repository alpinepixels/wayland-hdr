/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "DVDCodecs/Video/VideoFrameIdentity.h"
#include "GuiCompositionAlphaBlend.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace KODI::VIDEO
{
// Qualified ordinary HDR10 PQ is contained to the nominal encoded domain
// before inverse ST.2084, and the resulting linear target is contained to the
// exact project PQ ceiling. These are semantic bounds; backend evidence must
// prove that the corresponding operations actually ran.
inline constexpr double HDR10_PQ_COMPONENT_MIN = 0.0;
inline constexpr double HDR10_PQ_COMPONENT_MAX = 1.0;
inline constexpr double HDR10_PQ_OUTPUT_MAX_NITS = 10000.0;
// A tone-mapped SDR output is contained to [0, SDR white] in the linear BT.709 composition
// domain, where SDR white is 1.0 working unit (203 nits).
inline constexpr double SDR_LINEAR_OUTPUT_DOMAIN_MAXIMUM = 1.0;

[[nodiscard]] constexpr double ContainHdr10PqComponent(double component) noexcept
{
  return component < HDR10_PQ_COMPONENT_MIN ? HDR10_PQ_COMPONENT_MIN
         : component > HDR10_PQ_COMPONENT_MAX ? HDR10_PQ_COMPONENT_MAX
                                              : component;
}

// Field operation the backend execution layer attests it actually ran as part
// of the qualified reconstruction. This is execution evidence established by
// the processing layer from the parameters it handed to the backend, not a
// presentation choice: RenderManager authorises the deinterlace method, the
// backend reports which operation realised it, and the semantic policy checks
// that the two agree before it derives the resulting envelope.
enum class VideoReconstructionFieldOperation
{
  // Whole-frame sampling; no field operation ran.
  NONE,
  // Current field lines unmodified; each missing line is the equal-weight
  // average of its two neighbouring same-field lines, per plane and in the
  // source code domain, before any colour conversion. Convex, gain 1.
  BOB_LINE_AVERAGE,
};

[[nodiscard]] constexpr const char* VideoReconstructionFieldOperationName(
    VideoReconstructionFieldOperation operation) noexcept
{
  switch (operation)
  {
    case VideoReconstructionFieldOperation::NONE:
      return "NONE";
    case VideoReconstructionFieldOperation::BOB_LINE_AVERAGE:
      return "BOB_LINE_AVERAGE";
  }
  return "UNKNOWN";
}

// Backend execution layers may provide a compact, opaque qualification for
// reconstruction behavior. Semantic policy consumes only the numeric gain,
// identity and the attested field operation; it does not interpret backend
// filter configuration.
struct VideoReconstructionGainQualification
{
  double maximumGain{};
  uint64_t qualificationIdentity{};
  bool valid{false};
  VideoReconstructionFieldOperation fieldOperation{VideoReconstructionFieldOperation::NONE};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return valid && qualificationIdentity != 0 && std::isfinite(maximumGain) &&
           maximumGain >= 1.0;
  }

  friend bool operator==(const VideoReconstructionGainQualification&,
                         const VideoReconstructionGainQualification&) = default;
};

// Backend execution evidence that an intermediate transfer domain and the
// resulting linear target were explicitly contained. The semantic resolver
// consumes only these numeric facts and their qualification identity; it does
// not interpret a backend hook, shader, or renderer option.
struct VideoSignalContainmentQualification
{
  struct ExecutionIdentity
  {
    VideoPictureIdentity presentation;
    uint64_t targetGeneration{};
    uint64_t operationGeneration{};

    [[nodiscard]] bool IsValid() const noexcept
    {
      return presentation.IsPresentationAdmissible() && targetGeneration != 0 &&
             operationGeneration != 0;
    }
    friend bool operator==(const ExecutionIdentity&, const ExecutionIdentity&) = default;
  } execution;
  bool preTransferContainmentApplied{};
  bool linearTargetContainmentApplied{};
  double preTransferMinimum{};
  double preTransferMaximum{};
  double linearTargetMinimum{};
  double linearTargetMaximum{};
  uint64_t qualificationIdentity{};
  bool valid{false};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return valid && execution.IsValid() && preTransferContainmentApplied &&
           linearTargetContainmentApplied && qualificationIdentity != 0 &&
           std::isfinite(preTransferMinimum) && std::isfinite(preTransferMaximum) &&
           preTransferMinimum <= preTransferMaximum && std::isfinite(linearTargetMinimum) &&
           std::isfinite(linearTargetMaximum) && linearTargetMinimum <= linearTargetMaximum;
  }

  // Some authorised processing operations need only the final output-domain
  // proof. Keep that distinct from IsValid(), which continues to mean the
  // stronger HDR10 pre-transfer plus final-target containment contract.
  [[nodiscard]] bool IsOutputDomainQualified() const noexcept
  {
    constexpr double maximum =
        static_cast<double>(static_cast<float>(HDR10_PQ_OUTPUT_MAX_NITS / 203.0));
    return valid && execution.IsValid() && linearTargetContainmentApplied &&
           qualificationIdentity != 0 && std::isfinite(linearTargetMinimum) &&
           std::isfinite(linearTargetMaximum) && linearTargetMinimum >= 0.0 &&
           linearTargetMinimum <= linearTargetMaximum && linearTargetMaximum <= maximum;
  }

  friend bool operator==(const VideoSignalContainmentQualification&,
                         const VideoSignalContainmentQualification&) = default;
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
