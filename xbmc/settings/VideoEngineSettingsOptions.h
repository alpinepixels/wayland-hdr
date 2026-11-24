/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/ApplicationRendererSelection.h"
#include "settings/lib/SettingDefinitions.h"

namespace KODI::SETTINGS
{
struct IntegratedDecoderOptionLabels
{
  std::string automatic;
  std::string vulkanVideo;
  std::string vaapi;
  std::string software;
};

//! Build the decoder dropdown options from the committed graphics backend and effective next-start
//! renderer preference. Invalid persisted values are not added or rewritten by this provider.
StringSettingOptions BuildIntegratedDecoderPreferenceOptions(
    RenderBackend activeBackend,
    const EffectiveStartupRendererPreference& nextRenderer,
    bool haveVaapi,
    const IntegratedDecoderOptionLabels& labels);
} // namespace KODI::SETTINGS
