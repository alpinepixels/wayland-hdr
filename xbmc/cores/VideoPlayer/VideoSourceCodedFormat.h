/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoSourceQualification.h"

#include <string_view>

extern "C"
{
#include <libavcodec/avcodec.h>
}

namespace KODI::VIDEO
{

VideoSourceCodedFormat NormalizeVideoSourceCodedFormat(AVCodecID codec,
                                                       int profile,
                                                       int level);

VideoSourceCodedFact NormalizeVideoSourceContainerFormat(std::string_view formatName);

} // namespace KODI::VIDEO
