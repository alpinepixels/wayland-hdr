/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::VIDEO
{

enum class VideoSettingsSourceKind
{
  UNKNOWN,
  SDR,
  HDR10,
  HDR10_PLUS,
  HLG,
  DOLBY_VISION_P5,
  DOLBY_VISION_P7,
  DOLBY_VISION_P7_FEL,
  DOLBY_VISION_P8_1,
  DOLBY_VISION_P8_4,
  DOLBY_VISION_OTHER,
};

enum class VideoSettingsPeakDetectionEffective
{
  DISABLED,
  ENABLED,
};

struct VideoSettingsPlaybackState
{
  bool valid{false};

  VideoSettingsSourceKind source{VideoSettingsSourceKind::UNKNOWN};
  int dolbyVisionProfile{0};

  bool peakDetectionKnown{false};
  VideoSettingsPeakDetectionEffective peakDetection{
      VideoSettingsPeakDetectionEffective::DISABLED};

  bool policyComparisonAvailable{false};
  bool policyCurrent{false};

  uint64_t presentationSettingsGeneration{0};
  uint64_t publishedSettingsGeneration{0};
};

} // namespace KODI::VIDEO
