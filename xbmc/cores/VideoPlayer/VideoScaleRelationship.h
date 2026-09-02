/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/Geometry.h"

namespace KODI::VIDEO
{

enum class VideoScaleRelationship
{
  UNKNOWN,
  ONE_TO_ONE,
  UPSCALE,
  DOWNSCALE,
  MIXED,
};

struct VideoScaleState
{
  VideoScaleRelationship relationship{VideoScaleRelationship::UNKNOWN};
  double scaleX{0.0};
  double scaleY{0.0};
};

[[nodiscard]] VideoScaleState ResolveVideoScaleRelationship(const CRect& source,
                                                            const CRect& destination,
                                                            unsigned int orientation);

} // namespace KODI::VIDEO
