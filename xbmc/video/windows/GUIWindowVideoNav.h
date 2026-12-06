/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GUIWindowVideoBase.h"

class CFileItemList;
enum class WatchedMode;

enum class SelectFirstUnwatchedItem
{
  NEVER = 0,
  ON_FIRST_ENTRY = 1,
  ALWAYS = 2
};

enum class IncludeAllSeasonsAndSpecials
{
  NEITHER = 0,
  BOTH = 1,
  ALL_SEASONS = 2,
  SPECIALS = 3
};

class CGUIWindowVideoNav : public CGUIWindowVideoBase
{
public:
  bool SupportsGuiOnlyRetention() const override { return true; }


  CGUIWindowVideoNav(void);
  ~CGUIWindowVideoNav(void) override;

  bool OnAction(const CAction &action) override;
  bool OnMessage(CGUIMessage& message) override;

protected:
  bool ApplyWatchedFilter(CFileItemList &items);
  bool GetFilteredItems(const std::string& filter, CFileItemList& items,
                        CFileItemList* advancedResult = nullptr) override;

  void OnItemLoaded(CFileItem* pItem) override {};

  // override base class methods
  bool Update(const std::string &strDirectory, bool updateFilterPath = true) override;
  bool GetDirectory(const std::string &strDirectory, CFileItemList &items) override;
  bool FinalizeRetrievedDirectory(const std::string& strDirectory,
                                  CFileItemList& items,
                                  const std::string* parentItemPath = nullptr) override;
  std::optional<std::string> GetDirectoryContinuation(const CFileItemList& items) override;
  bool CanPrepareSeasonNavigation(const std::string& path) const override;
  static std::optional<std::string> SeasonFlatteningPath(const CFileItemList& items,
                                                         int flatten,
                                                         WatchedMode watchedMode);
  std::unique_ptr<XFILE::CVirtualDirectory> CreateIndependentPluginRequest(
      const CURL& url) override;
  std::unique_ptr<XFILE::CVirtualDirectory> CreateForegroundNavigationRequest(
      const CURL& url) override;
  void BeforeIndependentDirectoryPublication() override;
  void AfterIndependentDirectoryPublication() override;
  void ApplyAcceptedDirectoryState(const CFileItemList& items) override;
  void UpdateButtons() override;
  void DoSearch(const std::string& strSearch, CFileItemList& items) override;
  void OnDeleteItem(const CFileItemPtr& pItem) override;
  void GetContextButtons(int itemNumber, CContextButtons &buttons) override;
  bool OnPopupMenu(int iItem) override;
  bool OnContextButton(int itemNumber, CONTEXT_BUTTON button) override;
  bool OnAddMediaSource() override;
  bool OnClick(int iItem, const std::string &player = "") override;
  std::string GetStartFolder(const std::string &dir) override;

  std::vector<CMediaSource> m_shares;
  WatchedMode m_watchedMode; // forward-declared type, initialized in constructor to avoid #include
  bool m_persistWatchedMode = true;

private:
  virtual SelectFirstUnwatchedItem GetSettingSelectFirstUnwatchedItem();
  virtual IncludeAllSeasonsAndSpecials GetSettingIncludeAllSeasonsAndSpecials();
  virtual int GetFirstUnwatchedItemIndex(bool includeAllSeasons, bool includeSpecials);
  int GetFirstSelectedItemIndex() const;
  void SelectDefaultItem();
};
