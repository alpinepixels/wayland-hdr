/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfoProvider.h"

#include <map>
#include <optional>

namespace KODI::GUILIB::GUIINFO
{

class CGUIInfo;

class CGUIControlsGUIInfo : public CGUIInfoProvider
{
public:
  ~CGUIControlsGUIInfo() override = default;

  // KODI::GUILIB::GUIINFO::IGUIInfoProvider implementation
  bool InitCurrentItem(CFileItem* item) override;
  bool GetLabel(std::string& value,
                const CFileItem* item,
                int contextWindow,
                const CGUIInfo& info,
                std::string* fallback) const override;
  bool GetInt(int& value,
              const CGUIListItem* item,
              int contextWindow,
              const CGUIInfo& info) const override;
  bool GetBool(bool& value,
               const CGUIListItem* item,
               int contextWindow,
               const CGUIInfo& info) const override;

  // Caller owns the graphics and FrameMove guards. Unanswered or unqualified
  // routes must run the ordinary provider chain.
  std::optional<bool> TryGetContainerUpdating(int contextWindow, const CGUIInfo& info) const;
  std::optional<bool> TryObserveIndexedContainerUpdating(int contextWindow,
                                                         const CGUIInfo& info) const;

  void SetNextWindow(int windowID) { m_nextWindowID = windowID; }
  void SetPreviousWindow(int windowID) { m_prevWindowID = windowID; }
  // Window initialization runs on the GUI owner under its existing guards.
  int GetPreviousWindow() const { return m_prevWindowID; }

  /*! \brief containers call this to specify that the focus is changing
   \param id control id
   \param next true if we're moving to the next item, false if previous
   \param scrolling true if the container is scrolling, false if the movement requires no scroll
   */
  void SetContainerMoving(int id, bool next, bool scrolling);
  void ResetContainerMovingCache();

  // In the absence of a content source, window membership/activation owns
  // changes to the negative answer. Real content producers are not qualified.
  bool CanObserveAbsentContainerContent(int contextWindow) const;
  bool CanObserveAbsentContainerLabel(int contextWindow, const CGUIInfo& info) const;
  bool CanObserveAbsentMediaWindow(int contextWindow) const;
  bool CanObserveIndexedControlState(int contextWindow, const CGUIInfo& info) const;
  bool CanObserveIndexedContainerCursor(int contextWindow, const CGUIInfo& info) const;
  bool CanObserveIndexedContainerGeometry(int contextWindow, const CGUIInfo& info, bool label) const;
  bool CanObserveIndexedContainerScrolling(int contextWindow, const CGUIInfo& info) const;
  bool CanObserveImplicitMediaView(int contextWindow, const CGUIInfo& info, bool label) const;
  bool CanObserveImplicitFocusedContainerCondition(int contextWindow, const CGUIInfo& info) const;

private:
  int m_nextWindowID = WINDOW_INVALID;
  int m_prevWindowID = WINDOW_INVALID;

  std::map<int, int> m_containerMoves; // direction of list moving
};

} // namespace KODI::GUILIB::GUIINFO
