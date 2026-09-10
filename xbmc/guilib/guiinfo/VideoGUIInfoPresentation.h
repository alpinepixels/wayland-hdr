/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoSourceQualification.h"

#include <string>

namespace KODI::GUILIB::GUIINFO
{

std::string GetPresentationCodedFactValue(const KODI::VIDEO::VideoSourceCodedFact& fact);
std::string FormatPresentationCodedSource(
    const KODI::VIDEO::VideoSourceCodedFormat& coded);

} // namespace KODI::GUILIB::GUIINFO
