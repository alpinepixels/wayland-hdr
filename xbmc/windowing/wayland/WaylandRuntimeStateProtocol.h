/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/ActorProtocol.h"
#include "utils/Geometry.h"

#include <cmath>
#include <cstdlib>

namespace KODI::WINDOWING::WAYLAND::WinSystemWaylandProtocol
{
enum OutMessage
{
  CONFIGURE,
  OUTPUT_HOTPLUG,
  BUFFER_SCALE,
  OUTPUT_AUTHORITY_INVALIDATION,
  //! The output the surface is on changed; buffer geometry derived from it may change.
  OUTPUT_GEOMETRY
};

struct MsgBufferScale
{
  double scale;
};

inline CSizeInt ScaleExtent(CSizeInt logicalExtent, double scale)
{
  return {static_cast<int>(std::round(static_cast<double>(logicalExtent.Width()) * scale)),
          static_cast<int>(std::round(static_cast<double>(logicalExtent.Height()) * scale))};
}

//! Ordinary windowed geometry needs the application resize handshake even when the
//! physical display mode has not changed. State-only configures do not.
inline bool NeedsWindowedResize(bool wasFullscreen,
                               bool fullscreen,
                               CSizeInt oldLogical,
                               CSizeInt newLogical,
                               CSizeInt oldDrawable,
                               CSizeInt newDrawable)
{
  return !wasFullscreen && !fullscreen &&
         (oldLogical != newLogical || oldDrawable != newDrawable);
}

//! A fullscreen drawable matching an observed physical mode also needs the application
//! to adopt that mode if its GUI layout still uses the old extent. A newly available
//! physical observation can arrive after the drawable itself has already changed.
inline bool NeedsFullscreenModeReconciliation(bool wasFullscreen,
                                              bool fullscreen,
                                              bool physicalModeBecameAvailable,
                                              CSizeInt oldDrawable,
                                              CSizeInt newDrawable,
                                              CSizeInt guiExtent,
                                              CSizeInt physicalExtent)
{
  return wasFullscreen && fullscreen && newDrawable.Width() > 0 && newDrawable.Height() > 0 &&
         physicalExtent == newDrawable && guiExtent != newDrawable &&
         (oldDrawable != newDrawable || physicalModeBecameAvailable);
}

//! Buffer extent for a fullscreen surface on an output with the given native mode.
//!
//! The fractional-scale rule (logical extent x scale, rounded) only approximates the output's
//! pixel grid when the scale does not divide the mode: at 170% a 2160-line output has a
//! 1271-line logical surface (2160 / 1.7 = 1270.6) and 1271 x 1.7 rounds to 2161. A fullscreen
//! surface covering the output is the output, so when the scaled extent is that rounding drift
//! away from the native mode, use the native mode. The viewport still maps the whole buffer onto
//! the logical surface, and the compositor can present (or scan out) the buffer without
//! resampling it. Any other extent (another output size, a rotated output) keeps the scaled one.
inline CSizeInt FullscreenBufferExtent(CSizeInt logicalExtent, double scale, CSizeInt nativeExtent)
{
  const auto scaled = ScaleExtent(logicalExtent, scale);
  if (nativeExtent.Width() <= 0 || nativeExtent.Height() <= 0 || !(scale > 0.0))
    return scaled;
  // Logical rounding is at most half a logical pixel, i.e. scale / 2 buffer pixels.
  const int drift = static_cast<int>(std::ceil(scale / 2.0));
  if (std::abs(scaled.Width() - nativeExtent.Width()) <= drift &&
      std::abs(scaled.Height() - nativeExtent.Height()) <= drift)
    return nativeExtent;
  return scaled;
}

inline void QueueOutputGeometry(Actor::Protocol& protocol)
{
  protocol.SendOutMessage(OUTPUT_GEOMETRY);
}

inline void QueueBufferScale(Actor::Protocol& protocol, double scale)
{
  const MsgBufferScale message{scale};
  protocol.SendOutMessage(BUFFER_SCALE, &message, sizeof(message));
}

inline bool ReadBufferScale(const Actor::Message& message,
                            bool surfaceSupportsBufferScale,
                            double& scale)
{
  if (message.signal != BUFFER_SCALE || !surfaceSupportsBufferScale)
    return false;

  scale = reinterpret_cast<const MsgBufferScale*>(message.data)->scale;
  return true;
}
} // namespace KODI::WINDOWING::WAYLAND::WinSystemWaylandProtocol
