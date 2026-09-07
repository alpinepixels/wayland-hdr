/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GuiCompositionColorDomain.h"

namespace KODI::VIDEO
{

enum class GuiAlphaPresence
{
  UNKNOWN,
  ABSENT,
  PRESENT,
};

enum class GuiAlphaMeaning
{
  UNKNOWN,
  NOT_APPLICABLE,
  OPACITY,
  COVERAGE,
  ACCUMULATED_COVERAGE,
};

enum class GuiAlphaAssociation
{
  UNKNOWN,
  NOT_APPLICABLE,
  STRAIGHT,
  PREMULTIPLIED,
};

enum class GuiAlphaProvenance
{
  UNKNOWN,
  KODI_GUI_CONVENTION,
};

struct GuiSourceAlphaSemantics
{
  GuiAlphaPresence presence{GuiAlphaPresence::UNKNOWN};
  GuiAlphaMeaning meaning{GuiAlphaMeaning::UNKNOWN};
  GuiAlphaAssociation association{GuiAlphaAssociation::UNKNOWN};
  GuiAlphaProvenance provenance{GuiAlphaProvenance::UNKNOWN};

  [[nodiscard]] static constexpr GuiSourceAlphaSemantics Unknown() { return {}; }

  [[nodiscard]] static constexpr GuiSourceAlphaSemantics OpaqueGuiTexture()
  {
    return {GuiAlphaPresence::ABSENT, GuiAlphaMeaning::NOT_APPLICABLE,
            GuiAlphaAssociation::NOT_APPLICABLE, GuiAlphaProvenance::KODI_GUI_CONVENTION};
  }

  [[nodiscard]] static constexpr GuiSourceAlphaSemantics StraightOpacity()
  {
    return {GuiAlphaPresence::PRESENT, GuiAlphaMeaning::OPACITY,
            GuiAlphaAssociation::STRAIGHT, GuiAlphaProvenance::KODI_GUI_CONVENTION};
  }

  [[nodiscard]] static constexpr GuiSourceAlphaSemantics PremultipliedOpacity()
  {
    return {GuiAlphaPresence::PRESENT, GuiAlphaMeaning::OPACITY,
            GuiAlphaAssociation::PREMULTIPLIED, GuiAlphaProvenance::KODI_GUI_CONVENTION};
  }

  [[nodiscard]] static constexpr GuiSourceAlphaSemantics GlyphCoverage()
  {
    return {GuiAlphaPresence::PRESENT, GuiAlphaMeaning::COVERAGE,
            GuiAlphaAssociation::NOT_APPLICABLE, GuiAlphaProvenance::KODI_GUI_CONVENTION};
  }

  [[nodiscard]] constexpr bool IsStructurallyValid() const
  {
    if (presence == GuiAlphaPresence::UNKNOWN)
      return meaning == GuiAlphaMeaning::UNKNOWN &&
             association == GuiAlphaAssociation::UNKNOWN &&
             provenance == GuiAlphaProvenance::UNKNOWN;

    if (provenance == GuiAlphaProvenance::UNKNOWN)
      return false;

    if (presence == GuiAlphaPresence::ABSENT)
      return meaning == GuiAlphaMeaning::NOT_APPLICABLE &&
             association == GuiAlphaAssociation::NOT_APPLICABLE;

    if (meaning == GuiAlphaMeaning::COVERAGE)
      return association == GuiAlphaAssociation::NOT_APPLICABLE;

    return meaning == GuiAlphaMeaning::OPACITY &&
           association != GuiAlphaAssociation::NOT_APPLICABLE;
  }

  constexpr bool operator==(const GuiSourceAlphaSemantics&) const = default;
};

struct GuiCompositeAlphaSemantics
{
  GuiAlphaMeaning meaning{GuiAlphaMeaning::UNKNOWN};
  GuiAlphaAssociation association{GuiAlphaAssociation::UNKNOWN};

  [[nodiscard]] static constexpr GuiCompositeAlphaSemantics Unknown() { return {}; }

  [[nodiscard]] static constexpr GuiCompositeAlphaSemantics Canonical()
  {
    return {GuiAlphaMeaning::ACCUMULATED_COVERAGE, GuiAlphaAssociation::PREMULTIPLIED};
  }

  [[nodiscard]] constexpr bool IsStructurallyValid() const
  {
    return (meaning == GuiAlphaMeaning::UNKNOWN &&
            association == GuiAlphaAssociation::UNKNOWN) ||
           (meaning == GuiAlphaMeaning::ACCUMULATED_COVERAGE &&
            association == GuiAlphaAssociation::PREMULTIPLIED);
  }

  constexpr bool operator==(const GuiCompositeAlphaSemantics&) const = default;
};

enum class GuiBlendOperator
{
  UNKNOWN,
  SOURCE_OVER,
};

struct GuiBlendContract
{
  GuiCompositionColorDomain workingDomain;
  GuiBlendOperator operation{GuiBlendOperator::UNKNOWN};
  GuiCompositeAlphaSemantics resultAlpha;

  [[nodiscard]] static constexpr GuiBlendContract Canonical(
      GuiCompositionColorDomain domain)
  {
    return {domain, GuiBlendOperator::SOURCE_OVER, GuiCompositeAlphaSemantics::Canonical()};
  }

  [[nodiscard]] constexpr bool IsStructurallyValid() const
  {
    return workingDomain.IsStructurallyValid() && operation != GuiBlendOperator::UNKNOWN &&
           resultAlpha.IsStructurallyValid();
  }

  constexpr bool operator==(const GuiBlendContract&) const = default;
};

enum class GuiBlendQualification
{
  UNKNOWN,
  INVALID,
  CONVERSION_REQUIRED,
  VALID,
};

// This is a semantic classification. It does not report backend capability
// and does not perform conversion or rendering.
[[nodiscard]] constexpr GuiBlendQualification QualifyGuiSourceOver(
    const GuiSourceAlphaSemantics& source, const GuiBlendContract& blend)
{
  if (!source.IsStructurallyValid() || !blend.IsStructurallyValid() ||
      blend.operation != GuiBlendOperator::SOURCE_OVER ||
      blend.resultAlpha != GuiCompositeAlphaSemantics::Canonical())
    return GuiBlendQualification::INVALID;

  if (source.presence == GuiAlphaPresence::UNKNOWN ||
      source.meaning == GuiAlphaMeaning::UNKNOWN ||
      (source.meaning == GuiAlphaMeaning::OPACITY &&
       source.association == GuiAlphaAssociation::UNKNOWN) ||
      blend.workingDomain.qualification != GuiColorDomainQualification::QUALIFIED)
    return GuiBlendQualification::UNKNOWN;

  if (blend.workingDomain.transfer != GuiColorTransfer::LINEAR)
    return GuiBlendQualification::CONVERSION_REQUIRED;

  return GuiBlendQualification::VALID;
}

} // namespace KODI::VIDEO
