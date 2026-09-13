/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "PlayerInfoVideoSnapshot.h"
#include "PlayerInfoVideoViewModel.h"
#include "guilib/GUIDialog.h"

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

  void RefreshVideoState(KODI::VIDEO::VideoPresentationInfo presentation);

  VideoRefreshState m_videoRefresh;

  friend class PlayerInfoVideoRefreshStateTestAccess;
};
