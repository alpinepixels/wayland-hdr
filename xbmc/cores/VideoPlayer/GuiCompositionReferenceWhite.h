/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GuiCompositionColorDomain.h"
#include "VideoColorPolicy.h"

#include <cmath>
#include <optional>

namespace KODI::VIDEO
{

enum class GuiReferenceWhiteQualification
{
  UNKNOWN,
  QUALIFIED,
};

struct GuiReferenceWhite
{
  GuiReferenceWhiteQualification qualification{GuiReferenceWhiteQualification::UNKNOWN};
  std::optional<float> nits;
  GuiReferenceWhiteProvenance provenance{GuiReferenceWhiteProvenance::NONE};

  [[nodiscard]] static constexpr GuiReferenceWhite Unknown() { return {}; }

  [[nodiscard]] static GuiReferenceWhite Qualified(float value,
                                                   GuiReferenceWhiteProvenance source)
  {
    return {GuiReferenceWhiteQualification::QUALIFIED, value, source};
  }

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (qualification == GuiReferenceWhiteQualification::UNKNOWN)
      return !nits && provenance == GuiReferenceWhiteProvenance::NONE;

    return nits && std::isfinite(*nits) && *nits > 0.0F &&
           provenance != GuiReferenceWhiteProvenance::NONE;
  }

  constexpr bool operator==(const GuiReferenceWhite&) const = default;
};

// Resolves only the photometric relationship of a qualified GUI source and
// working domain. It does not select an output or perform any conversion.
[[nodiscard]] GuiReferenceWhite ResolveGuiReferenceWhite(
    const GuiSourceColorDomain& source,
    const GuiCompositionColorDomain& working,
    const OutputEnvironmentSnapshot& environment);

} // namespace KODI::VIDEO
