/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>

namespace KODI::VIDEO
{

struct VideoPresentationInfo;

enum class VideoSettingAvailability
{
  UNKNOWN,
  HIDDEN,
  UNAVAILABLE,
  AVAILABLE,
};

enum class VideoSettingApplicabilityReason
{
  UNKNOWN,
  NO_EXACT_CURRENT_PRESENTATION,
  PRESENTATION_INFORMATION_INCOMPLETE,
  SOURCE_FACT_UNRESOLVED,
  RENDERER_UNSUPPORTED,
  NOT_MEANINGFUL_FOR_CURRENT_SOURCE,
  NOT_MEANINGFUL_FOR_CURRENT_EXECUTION,
  NOT_MEANINGFUL_FOR_CURRENT_SCALE,
  NOT_MEANINGFUL_FOR_CURRENT_OUTPUT,
  APPLICABLE,
};

struct VideoSettingApplicability
{
  VideoSettingAvailability availability{VideoSettingAvailability::UNKNOWN};
  VideoSettingApplicabilityReason reason{VideoSettingApplicabilityReason::UNKNOWN};
};

struct VideoSettingsCapabilities
{
  VideoSettingApplicability peakDetection;
  VideoSettingApplicability toneMapping;
  VideoSettingApplicability deinterlace;
  VideoSettingApplicability scalingMethod;
  VideoSettingApplicability deband;
  VideoSettingApplicability viewMode;
  VideoSettingApplicability zoom;
  VideoSettingApplicability verticalShift;
  VideoSettingApplicability pixelRatio;
  VideoSettingApplicability postProcessing;
  VideoSettingApplicability brightness;
  VideoSettingApplicability contrast;
  VideoSettingApplicability gamma;
  VideoSettingApplicability noiseReduction;
  VideoSettingApplicability sharpness;
  VideoSettingApplicability nonLinearStretch;
  VideoSettingApplicability stereo;
  VideoSettingApplicability stereoInvert;
  VideoSettingApplicability videoStreamSelection;
  VideoSettingApplicability orientation;
  VideoSettingApplicability toneMappingParameter;
  VideoSettingApplicability saveDefaults;
  VideoSettingApplicability calibration;
};

[[nodiscard]] bool IsVideoViewModeOptionApplicable(int viewMode,
                                                    const VideoPresentationInfo& presentation);

[[nodiscard]] VideoSettingsCapabilities ResolveVideoSettingsCapabilities(
    const VideoPresentationInfo& presentation);

} // namespace KODI::VIDEO
