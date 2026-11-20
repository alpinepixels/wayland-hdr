/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "cores/VideoPlayer/VideoPresentationInfo.h"
#include "cores/VideoPlayer/VideoSettingsCapabilities.h"
#include "settings/dialogs/GUIDialogSettingsManualBase.h"

#include <bitset>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

struct IntegerSettingOption;
class CAction;

class CGUIDialogVideoSettings : public CGUIDialogSettingsManualBase
{
public:
  CGUIDialogVideoSettings();
  ~CGUIDialogVideoSettings() override;

protected:
  bool OnAction(const CAction& action) override;
  void FrameMove() override;

  // implementations of ISettingCallback
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;

  void AddVideoStreams(const std::shared_ptr<CSettingGroup>& group, const std::string& settingId);
  static void VideoStreamsOptionFiller(const std::shared_ptr<const CSetting>& setting,
                                       std::vector<IntegerSettingOption>& list,
                                       int& current);

  static void VideoOrientationFiller(const std::shared_ptr<const CSetting>& setting,
                                     std::vector<IntegerSettingOption>& list,
                                     int& current);

  static std::string FormatFlags(StreamFlags flags);

  // specialization of CGUIDialogSettingsBase
  bool AllowResettingSettings() const override { return false; }
  bool Save() override;
  void SetupView() override;

  // specialization of CGUIDialogSettingsManualBase
  void InitializeSettings() override;

private:
  void RefreshVideoSettingsApplicability();
  void ApplyVideoSettingsApplicability(
      const KODI::VIDEO::VideoSettingsCapabilities& capabilities);
  void RefreshVideoSettingOptions(const KODI::VIDEO::VideoPresentationInfo& presentation);

  void UpdateContextPlaybackState();

  int m_videoStream;
  bool m_viewModeChanged = false;
  std::optional<std::bitset<static_cast<std::size_t>(VS_INTERLACEMETHOD_MAX)>>
      m_lastDeinterlaceMethods;
  std::optional<std::bitset<static_cast<std::size_t>(VS_SCALINGMETHOD_MAX)>>
      m_lastScalingMethods;
  std::optional<std::bitset<KODI::VIDEO::RENDER_FEATURE_CAPABILITY_COUNT>> m_lastRenderFeatures;
  std::optional<unsigned int> m_lastSelectableVideoStreamCount;
  std::optional<std::tuple<int, int, float>> m_lastToneMapOptionState;
  bool m_contextHelpVisible = false;
  std::string m_playbackSourceLabel;
  std::string m_contextPlaybackStatus;
  bool m_contextPlaybackStatusAvailable = false;
};
