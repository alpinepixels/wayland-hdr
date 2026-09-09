/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/TimingConstants.h"

extern "C"
{
#include <libavformat/avformat.h>
}

inline AVDiscard ResolveFFmpegPlaybackDiscard(int speed, int maxSmoothFF)
{
  if (speed > maxSmoothFF * DVD_PLAYSPEED_NORMAL)
    return AVDISCARD_NONKEY;
  else if (speed > 2 * DVD_PLAYSPEED_NORMAL)
    return AVDISCARD_BIDIR;
  else if (speed < DVD_PLAYSPEED_PAUSE)
    return AVDISCARD_NONKEY;

  return AVDISCARD_NONE;
}
