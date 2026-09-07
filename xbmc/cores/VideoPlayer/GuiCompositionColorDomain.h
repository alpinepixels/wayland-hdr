/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

namespace KODI::VIDEO
{

enum class GuiColorModel
{
  UNKNOWN,
  RGB,
};

enum class GuiColorPrimaries
{
  UNKNOWN,
  BT709,
  BT2020,
};

enum class GuiColorTransfer
{
  UNKNOWN,
  SRGB,
  LINEAR,
  PQ,
  HLG,
};

enum class GuiColorDomainQualification
{
  UNKNOWN,
  QUALIFIED,
};

enum class GuiColorLinearity
{
  UNKNOWN,
  LINEAR,
  NONLINEAR,
};

enum class GuiSourceColorProvenance
{
  UNKNOWN,
  KODI_GUI_CONVENTION,
};

struct GuiSourceColorDomain
{
  GuiColorModel model{GuiColorModel::UNKNOWN};
  GuiColorPrimaries primaries{GuiColorPrimaries::UNKNOWN};
  GuiColorTransfer transfer{GuiColorTransfer::UNKNOWN};
  GuiColorDomainQualification qualification{GuiColorDomainQualification::UNKNOWN};
  GuiSourceColorProvenance provenance{GuiSourceColorProvenance::UNKNOWN};

  [[nodiscard]] static constexpr GuiSourceColorDomain Unknown() { return {}; }

  [[nodiscard]] static constexpr GuiSourceColorDomain KodiGuiConvention()
  {
    return {GuiColorModel::RGB, GuiColorPrimaries::BT709, GuiColorTransfer::SRGB,
            GuiColorDomainQualification::QUALIFIED,
            GuiSourceColorProvenance::KODI_GUI_CONVENTION};
  }

  [[nodiscard]] constexpr bool IsStructurallyValid() const
  {
    if (qualification == GuiColorDomainQualification::UNKNOWN)
      return provenance == GuiSourceColorProvenance::UNKNOWN;

    return model != GuiColorModel::UNKNOWN && primaries != GuiColorPrimaries::UNKNOWN &&
           transfer != GuiColorTransfer::UNKNOWN &&
           provenance != GuiSourceColorProvenance::UNKNOWN;
  }

  [[nodiscard]] constexpr GuiColorLinearity GetLinearity() const
  {
    switch (transfer)
    {
      case GuiColorTransfer::LINEAR:
        return GuiColorLinearity::LINEAR;
      case GuiColorTransfer::SRGB:
      case GuiColorTransfer::PQ:
      case GuiColorTransfer::HLG:
        return GuiColorLinearity::NONLINEAR;
      case GuiColorTransfer::UNKNOWN:
        return GuiColorLinearity::UNKNOWN;
    }
    return GuiColorLinearity::UNKNOWN;
  }

  constexpr bool operator==(const GuiSourceColorDomain&) const = default;
};

struct GuiCompositionColorDomain
{
  GuiColorModel model{GuiColorModel::UNKNOWN};
  GuiColorPrimaries primaries{GuiColorPrimaries::UNKNOWN};
  GuiColorTransfer transfer{GuiColorTransfer::UNKNOWN};
  GuiColorDomainQualification qualification{GuiColorDomainQualification::UNKNOWN};

  [[nodiscard]] static constexpr GuiCompositionColorDomain Unknown() { return {}; }

  [[nodiscard]] constexpr bool IsStructurallyValid() const
  {
    if (qualification == GuiColorDomainQualification::UNKNOWN)
      return true;

    return model != GuiColorModel::UNKNOWN && primaries != GuiColorPrimaries::UNKNOWN &&
           transfer != GuiColorTransfer::UNKNOWN;
  }

  [[nodiscard]] constexpr GuiColorLinearity GetLinearity() const
  {
    switch (transfer)
    {
      case GuiColorTransfer::LINEAR:
        return GuiColorLinearity::LINEAR;
      case GuiColorTransfer::SRGB:
      case GuiColorTransfer::PQ:
      case GuiColorTransfer::HLG:
        return GuiColorLinearity::NONLINEAR;
      case GuiColorTransfer::UNKNOWN:
        return GuiColorLinearity::UNKNOWN;
    }
    return GuiColorLinearity::UNKNOWN;
  }

  constexpr bool operator==(const GuiCompositionColorDomain&) const = default;
};

enum class GuiColorConversionRequirement
{
  NOT_REQUIRED,
  REQUIRED,
  UNKNOWN,
};

[[nodiscard]] constexpr GuiColorConversionRequirement ClassifyGuiColorConversion(
    const GuiSourceColorDomain& source, const GuiCompositionColorDomain& working)
{
  if (!source.IsStructurallyValid() || !working.IsStructurallyValid() ||
      source.qualification != GuiColorDomainQualification::QUALIFIED ||
      working.qualification != GuiColorDomainQualification::QUALIFIED)
    return GuiColorConversionRequirement::UNKNOWN;

  if (source.model == GuiColorModel::UNKNOWN || source.primaries == GuiColorPrimaries::UNKNOWN ||
      source.transfer == GuiColorTransfer::UNKNOWN || working.model == GuiColorModel::UNKNOWN ||
      working.primaries == GuiColorPrimaries::UNKNOWN || working.transfer == GuiColorTransfer::UNKNOWN)
    return GuiColorConversionRequirement::UNKNOWN;

  return source.model == working.model && source.primaries == working.primaries &&
                 source.transfer == working.transfer
             ? GuiColorConversionRequirement::NOT_REQUIRED
             : GuiColorConversionRequirement::REQUIRED;
}

} // namespace KODI::VIDEO
