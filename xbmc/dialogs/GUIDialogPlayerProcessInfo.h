/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "PlayerInfoAudioSnapshot.h"
#include "PlayerInfoAudioViewModel.h"
#include "PlayerInfoVideoSnapshot.h"
#include "PlayerInfoVideoViewModel.h"
#include "guilib/GUIDialog.h"

#include <optional>

class PlayerInfoAudioRefreshStateTestAccess;
class PlayerInfoVideoRefreshStateTestAccess;

class CGUIDialogPlayerProcessInfo : public CGUIDialog
{
public:
  CGUIDialogPlayerProcessInfo(void);
  ~CGUIDialogPlayerProcessInfo(void) override;

  bool OnAction(const CAction& action) override;

protected:
  void OnInitWindow() override;
  void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;

private:
  struct VideoRefreshState
  {
    PlayerInfoVideoSnapshot snapshot;
    PlayerInfoVideoViewModel viewModel;
  };

  struct AudioRefreshState
  {
    PlayerInfoAudioSnapshot snapshot;
    PlayerInfoAudioViewModel viewModel;
  };

  void RefreshVideoState(KODI::VIDEO::VideoPresentationInfo presentation);
  void RefreshAudioState(
      std::optional<KODI::AUDIO::AudioPresentationInfo> presentation);

  VideoRefreshState m_videoRefresh;
  AudioRefreshState m_audioRefresh;

  friend class PlayerInfoAudioRefreshStateTestAccess;
  friend class PlayerInfoVideoRefreshStateTestAccess;
};
