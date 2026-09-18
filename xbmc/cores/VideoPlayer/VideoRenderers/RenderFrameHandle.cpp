/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "RenderFrameHandle.h"

#include "utils/StringUtils.h"

std::string RenderFrameHandle::ToString() const
{
  return StringUtils::Format("slot {}:{}", index, generation);
}
