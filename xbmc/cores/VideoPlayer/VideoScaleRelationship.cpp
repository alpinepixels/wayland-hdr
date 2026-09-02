/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoScaleRelationship.h"

#include <cmath>

namespace KODI::VIDEO
{
namespace
{
// Effective renderer rectangles can contain sub-pixel rounding differences.
// This pixel-space tolerance is only for deciding whether an axis is
// effectively one-to-one; it does not change the returned axis magnitudes.
constexpr double ONE_TO_ONE_PIXEL_TOLERANCE = 0.5;
} // namespace

VideoScaleState ResolveVideoScaleRelationship(const CRect& source,
                                              const CRect& destination,
                                              unsigned int orientation)
{
  const double sourceWidth = source.Width();
  const double sourceHeight = source.Height();
  const double destinationWidth = destination.Width();
  const double destinationHeight = destination.Height();

  if (!std::isfinite(sourceWidth) || !std::isfinite(sourceHeight) ||
      !std::isfinite(destinationWidth) || !std::isfinite(destinationHeight) || sourceWidth <= 0.0 ||
      sourceHeight <= 0.0 || destinationWidth <= 0.0 || destinationHeight <= 0.0)
  {
    return {};
  }

  const unsigned int normalizedOrientation = orientation % 360;
  const bool quarterTurn = normalizedOrientation == 90 || normalizedOrientation == 270;
  if (normalizedOrientation != 0 && normalizedOrientation != 90 && normalizedOrientation != 180 &&
      normalizedOrientation != 270)
  {
    return {};
  }

  const double scaleX =
      quarterTurn ? destinationHeight / sourceWidth : destinationWidth / sourceWidth;
  const double scaleY =
      quarterTurn ? destinationWidth / sourceHeight : destinationHeight / sourceHeight;
  if (!std::isfinite(scaleX) || !std::isfinite(scaleY))
    return {};

  const double mappedDestinationWidth = quarterTurn ? destinationHeight : destinationWidth;
  const double mappedDestinationHeight = quarterTurn ? destinationWidth : destinationHeight;
  const bool xOne = std::abs(mappedDestinationWidth - sourceWidth) <= ONE_TO_ONE_PIXEL_TOLERANCE;
  const bool yOne = std::abs(mappedDestinationHeight - sourceHeight) <= ONE_TO_ONE_PIXEL_TOLERANCE;

  VideoScaleRelationship relationship;
  if (xOne && yOne)
    relationship = VideoScaleRelationship::ONE_TO_ONE;
  else if (xOne)
    relationship =
        scaleY > 1.0 ? VideoScaleRelationship::UPSCALE : VideoScaleRelationship::DOWNSCALE;
  else if (yOne)
    relationship =
        scaleX > 1.0 ? VideoScaleRelationship::UPSCALE : VideoScaleRelationship::DOWNSCALE;
  else if (scaleX > 1.0 && scaleY > 1.0)
    relationship = VideoScaleRelationship::UPSCALE;
  else if (scaleX < 1.0 && scaleY < 1.0)
    relationship = VideoScaleRelationship::DOWNSCALE;
  else
    relationship = VideoScaleRelationship::MIXED;

  return {relationship, scaleX, scaleY};
}

} // namespace KODI::VIDEO
