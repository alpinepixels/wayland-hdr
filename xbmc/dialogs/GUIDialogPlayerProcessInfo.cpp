/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogPlayerProcessInfo.h"

#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"

#include <utility>

CGUIDialogPlayerProcessInfo::CGUIDialogPlayerProcessInfo(void)
  : CGUIDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO, "DialogPlayerProcessInfo.xml")
{
  m_loadType = KEEP_IN_MEMORY;
}

CGUIDialogPlayerProcessInfo::~CGUIDialogPlayerProcessInfo(void) = default;

void CGUIDialogPlayerProcessInfo::OnInitWindow()
{
  CGUIDialog::OnInitWindow();
  SetInvalid();
}

void CGUIDialogPlayerProcessInfo::DoProcess(unsigned int currentTime,
                                            CDirtyRegionList& dirtyregions)
{
  const auto appPlayer = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  RefreshVideoState(appPlayer ? appPlayer->GetVideoPresentationInfo()
                              : KODI::VIDEO::VideoPresentationInfo{});
  SetInvalid();
  CGUIDialog::DoProcess(currentTime, dirtyregions);
}

void CGUIDialogPlayerProcessInfo::RefreshVideoState(KODI::VIDEO::VideoPresentationInfo presentation)
{
  PlayerInfoVideoSnapshot snapshot{std::move(presentation)};
  auto viewModel = BuildPlayerInfoVideoViewModel(snapshot);
  m_videoRefresh = {std::move(snapshot), std::move(viewModel)};
}

bool CGUIDialogPlayerProcessInfo::OnAction(const CAction& action)
{
  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO)
  {
    Close();
    return true;
  }
  return CGUIDialog::OnAction(action);
}
