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

namespace KODI::WINDOWING::WAYLAND::WinSystemWaylandProtocol
{
enum OutMessage
{
  CONFIGURE,
  OUTPUT_HOTPLUG,
  BUFFER_SCALE,
  OUTPUT_AUTHORITY_INVALIDATION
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
