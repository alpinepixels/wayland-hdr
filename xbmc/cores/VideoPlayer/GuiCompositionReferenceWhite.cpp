/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GuiCompositionReferenceWhite.h"

namespace KODI::VIDEO
{

GuiReferenceWhite ResolveGuiReferenceWhite(const GuiSourceColorDomain& source,
                                           const GuiCompositionColorDomain& working,
                                           const OutputEnvironmentSnapshot& environment)
{
  if (!source.IsStructurallyValid() || !working.IsStructurallyValid() ||
      source.qualification != GuiColorDomainQualification::QUALIFIED ||
      working.qualification != GuiColorDomainQualification::QUALIFIED ||
      ClassifyGuiColorConversion(source, working) == GuiColorConversionRequirement::UNKNOWN ||
      !environment.HasAuthoritativeGuiFacts() ||
      working.model != GuiColorModel::RGB || working.primaries != GuiColorPrimaries::BT2020 ||
      working.transfer != GuiColorTransfer::PQ || !environment.guiReferenceWhiteNits ||
      !std::isfinite(*environment.guiReferenceWhiteNits) ||
      *environment.guiReferenceWhiteNits <= 0.0F ||
      environment.guiReferenceWhiteProvenance == GuiReferenceWhiteProvenance::NONE)
  {
    return GuiReferenceWhite::Unknown();
  }

  return GuiReferenceWhite::Qualified(*environment.guiReferenceWhiteNits,
                                      environment.guiReferenceWhiteProvenance);
}

} // namespace KODI::VIDEO
