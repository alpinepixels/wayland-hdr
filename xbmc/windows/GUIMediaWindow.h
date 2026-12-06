/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "dialogs/GUIDialogContextMenu.h"
#include "filesystem/DirectoryHistory.h"
#include "filesystem/VirtualDirectory.h"
#include "guilib/GUIWindow.h"
#include "playlists/SmartPlayList.h"
#include "view/GUIViewControl.h"

#include <cstdint>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <source_location>
#include <vector>

class CEvent;
class CFileItemList;
class CGUIViewState;
enum class SourceType;

class TiXmlElement;

// base class for all media windows
class CGUIMediaWindow : public CGUIWindow
{
  struct ParentNavigation
  {
    std::size_t historyPops;
    std::string filterPath;
    std::string parentItemPath;
  };

public:
  CGUIMediaWindow(int id, const char *xmlFile);
  ~CGUIMediaWindow(void) override;

  // specializations of CGUIControl
  bool OnAction(const CAction &action) override;
  bool OnBack(int actionID) override;
  bool OnMessage(CGUIMessage& message) override;

  // specializations of CGUIWindow
  void OnWindowLoaded() override;
  void OnWindowUnload() override;
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;
  void OnWindowCloseRequested(int nextWindowID) override;
  bool IsMediaWindow() const  override { return true; }
  int GetViewContainerID() const  override { return m_viewControl.GetCurrentControl(); }
  int GetViewCount() const override { return m_viewControl.GetViewModeCount(); }
  bool HasPublishedViewSelection(const CGUIControl& control) const
  {
    return m_viewControl.HasPublishedSelection(*this, control);
  }
  bool HasListItems() const  override { return true; }
  CFileItemPtr GetCurrentListItem(int offset = 0) override;

  // custom methods
  virtual bool CanFilterAdvanced() { return m_canFilterAdvanced; }
  virtual bool IsFiltered();
  bool OwnsAdvancedFilterEdit(const std::shared_ptr<CGUIListItem>& token) const
  {
    return token && token == m_advancedFilterEditToken &&
           m_advancedFilterEditGeneration == m_directoryRequestGeneration && IsActive();
  }
  virtual bool IsSameStartFolder(const std::string &dir);

  virtual std::string GetRootPath() { return ""; }

  // Application shutdown revokes all admitted directory requests before stopping jobs.
  static void CancelOutstandingDirectoryPreparation();

  const CFileItemList &CurrentDirectory() const;
  const CGUIViewState *GetViewState() const;
  virtual bool UseFileDirectories() { return true; }

protected:
  // specializations of CGUIControlGroup
  CGUIControl *GetFirstFocusableControl(int id) override;

  bool Load(TiXmlElement *pRootElement) override;

  // custom methods
  virtual void SetupShares();
  virtual bool GoParentFolder();
  virtual bool OnClick(int iItem, const std::string &player = "");

  /* \brief React to a "Select" action on an item in a view.
   \param item selected item.
   \return true if the action is handled, false otherwise.
   */
  virtual bool OnSelect(int item);
  virtual bool OnPopupMenu(int iItem);
  void ExecutePluginContextMenuAction(const std::string& action);

  virtual void GetContextButtons(int itemNumber, CContextButtons& buttons) {}
  virtual bool OnContextButton(int itemNumber, CONTEXT_BUTTON button) { return false; }
  virtual bool OnAddMediaSource() { return false; }

  virtual void FormatItemLabels(CFileItemList &items, const LABEL_MASKS &labelMasks);
  virtual void UpdateButtons();
  void SaveControlStates() override;
  void RestoreControlStates() override;

  virtual bool GetDirectory(const std::string &strDirectory, CFileItemList &items);
  // Retrieval produces a private listing. Finalization runs on the window owner,
  // and only after the retrieval's registration and navigation authority are verified.
  virtual bool RetrieveDirectoryItems(const std::string& directory, CFileItemList& items);
  virtual bool FinalizeRetrievedDirectory(const std::string& directory,
                                          CFileItemList& items,
                                          const std::string* parentItemPath = nullptr);
  // Resolve at most one additional acquisition from private prepared items.
  // No owner-side finalization or publication occurs before it completes.
  virtual std::optional<std::string> GetDirectoryContinuation(const CFileItemList& items)
  {
    return std::nullopt;
  }
  virtual bool CanPrepareSeasonNavigation(const std::string& path) const { return false; }
  void ExcludeDirectoryItems(CFileItemList& items) const;
  // Only windows implementing the independent preparation contract opt in.
  virtual std::unique_ptr<XFILE::CVirtualDirectory> CreateIndependentPluginRequest(
      const CURL& url);
  virtual bool QueueDirectoryPreparation(std::function<void()> work);
  virtual std::unique_ptr<XFILE::CVirtualDirectory> CreateForegroundDirectoryRequest();
  virtual bool WaitForForegroundDirectoryPreparation(CEvent& completed);
  // Only audited callers may use admission semantics; Update continues to mean
  // successful publication, not merely that a directory request was queued.
  virtual std::unique_ptr<XFILE::CVirtualDirectory> CreateForegroundNavigationRequest(
      const CURL& url);
  enum class ForegroundRefresh
  {
    NONE,
    KEEP_CACHE,
    CLEAR_DISK_CACHE
  };
  bool BeginForegroundNavigation(const std::string& path,
                                 bool updateFilterPath,
                                 bool restoreControls,
                                 const CFileItem* directory = nullptr,
                                 const ParentNavigation* parent = nullptr,
                                 ForegroundRefresh refresh = ForegroundRefresh::NONE,
                                 bool resetHistory = false,
                                 bool recoverRoot = false,
                                 const CFileItem* searchResult = nullptr);
  bool BeginForegroundMessageUpdate(const std::string& path,
                                     bool updateFilterPath,
                                     bool clearCache,
                                     bool resetHistory = false);
  // Explicit search-result admission owns the selected item until publication.
  bool BeginForegroundSearchResult(const std::string& path,
                                   const CFileItem& result,
                                   bool resetHistory);
  virtual void SelectPublishedSearchResult(const CFileItem&) {}
  virtual bool BeginForegroundNavigationProgress(const std::shared_ptr<CGUIListItem>& token,
                                                 std::function<void()> cancel);
  virtual void EndForegroundNavigationProgress(const std::shared_ptr<CGUIListItem>& token);
  virtual void BeforeIndependentDirectoryPublication() {}
  virtual void AfterIndependentDirectoryPublication() {}
  // Derived live state must follow acceptance, not private directory finalization.
  virtual void ApplyAcceptedDirectoryState(const CFileItemList&) {}
  /*! \brief Retrieves the items from the given path and updates the list
   \param strDirectory The path to the directory to get the items from
   \param updateFilterPath Whether to update the filter path in m_strFilterPath or not
   \return true if the list was successfully updated otherwise false
   \sa GetDirectory
   \sa m_vecItems
   \sa m_strFilterPath
   */
  virtual bool Update(const std::string &strDirectory, bool updateFilterPath = true);
  /*! \brief Refreshes the current list by retrieving the lists's path
   \return true if the list was successfully refreshed otherwise false
   \sa Update
   \sa GetDirectory
   */
  virtual bool Refresh(bool clearCache = false);

  virtual void FormatAndSort(CFileItemList &items);
  virtual void OnPrepareFileItems(CFileItemList &items);
  virtual void OnCacheFileItems(CFileItemList &items);
  virtual void GetGroupedItems(CFileItemList &items) { }

  void ClearFileItems();
  virtual void SortItems(CFileItemList &items);

  /*! \brief Check if the given list can be advance filtered or not
   \param items List of items to check
   \return true if the list can be advance filtered otherwise false
   */
  virtual bool CheckFilterAdvanced(const CFileItemList& items,
                                   const std::string& filterPath) const
  {
    return false;
  }
  /*! \brief Check if the given path can contain a "filter" parameter
   \param strDirectory Path to check
   \return true if the given path can contain a "filter" parameter otherwise false
   */
  virtual bool CanContainFilter(const std::string &strDirectory) const { return false; }
  virtual bool Filter(bool advanced = true);

  /* \brief Called on response to a GUI_MSG_FILTER_ITEMS message
   Filters the current list with the given filter using FilterItems()
   \param filter the filter to use.
   \sa FilterItems
   */
  void OnFilterItems(const std::string &filter);

  /* \brief Retrieve the filtered item list
   \param filter filter to apply
   \param items CFileItemList to filter
   \sa OnFilterItems
   */
  virtual bool GetFilteredItems(const std::string& filter,
                                CFileItemList& items,
                                CFileItemList* advancedResult = nullptr);
  using AdvancedFilterQuery = std::function<bool(const KODI::PLAYLIST::CSmartPlaylist&,
                                                CFileItemList&,
                                                const std::string&)>;
  virtual AdvancedFilterQuery CreateAdvancedFilterQuery();
  bool BeginAdvancedFilterPreparation(const std::string& draft);

  /* \brief Retrieve the advance filtered item list
  \param items CFileItemList to filter
  \param hasNewItems Whether the filtered item list contains new items
                     which were not present in the original list
  \sa GetFilteredItems
  */
  bool GetAdvanceFilteredItems(CFileItemList& items, CFileItemList& resultItems);

  // check for a disc or connection
  virtual bool HaveDiscOrConnection(const std::string& strPath, SourceType iDriveType);
  void ShowShareErrorMessage(CFileItem* pItem) const;

  void SaveSelectedItemInHistory();
  void SaveSelectedItemInHistory(CDirectoryHistory& history);
  void RestoreSelectedItemFromHistory();
  void GetDirectoryHistoryString(const CFileItem* pItem, std::string& strHistoryString) const;
  bool SetHistoryForPath(const std::string& strDirectory);
  void BuildHistoryForPath(CDirectoryHistory& history,
                           const std::string& strDirectory,
                           const CFileItemList* items) const;
  virtual void LoadPlayList(const std::string& strFileName) {}
  virtual bool OnPlayMedia(int iItem, const std::string &player = "");
  virtual bool OnPlayAndQueueMedia(const CFileItemPtr& item, const std::string& player = "");
  void UpdateFileList();
  virtual void OnDeleteItem(int iItem);
  void OnRenameItem(int iItem);
  bool WaitForNetwork() const;
  std::unique_ptr<CFileItemList> GetDirectoryItems(const CURL& url,
                                                   bool useDir,
                                                   bool* cancelled = nullptr);

  /*! \brief Translate the folder to start in from the given quick path
   \param url the folder the user wants
   \return the resulting path */
  virtual std::string GetStartFolder(const std::string &url);

  /*! \brief Utility method to remove the given parameter from a path/URL
   \param strDirectory Path/URL from which to remove the given parameter
   \param strParameter Parameter to remove from the given path/URL
   \return Path/URL without the given parameter
   */
  static std::string RemoveParameterFromPath(const std::string &strDirectory, const std::string &strParameter);

  bool ProcessRenderLoop(bool renderOnly);

  /*!
   * \brief Helper function to remove the disc cache of <p> directory and possible dependencies
   * \param[in] directory Directory
   */
  void RemoveDiscCache(const std::string& directory) const;

  XFILE::CVirtualDirectory m_rootDir;
  CGUIViewControl m_viewControl;

  // current path and history
  CFileItemList* m_vecItems;
  CFileItemList* m_unfilteredItems;        ///< \brief items prior to filtering using FilterItems()
  CDirectoryHistory m_history;
  std::unique_ptr<CGUIViewState> m_guiState;
  std::atomic_bool m_vecItemsUpdating = {false};
  class CUpdateGuard
  {
  public:
    CUpdateGuard(std::atomic_bool &update) : m_update(update)
    {
      m_update = true;
    }
    ~CUpdateGuard()
    {
      m_update = false;
    }
  protected:
    std::atomic_bool &m_update;
  };

  // save control state on window exit
  int m_iLastControl;
  std::string m_startDirectory;

  KODI::PLAYLIST::CSmartPlaylist m_filter;
  bool m_canFilterAdvanced;
  /*! \brief Contains the path used for filtering (including any active filter)

   When Update() is called with a path to e.g. a smartplaylist or
   a library node filter, that "original" path will be stored in
   m_vecItems->m_strPath. But the path used by XBMC to retrieve
   those items from the database (Videodb:// or musicdb://)
   is stored in this member variable to still have access to it
   because it is used for filtering by appending the currently active
   filter as a "filter" parameter to the filter path/URL.

   \sa Update
   */
  std::string m_strFilterPath;
  bool m_backgroundLoad = false;
  uint64_t m_directoryRequestGeneration{0};
  uint64_t m_filterGeneration{0};
  uint64_t m_directoryCancellationGeneration{0};

private:
  struct DirectoryUpdate
  {
    std::string path;
    std::string previousPath;
    std::shared_ptr<CGUIWindow> window;
    uint64_t requestGeneration;
    uint64_t filterGeneration;
    uint64_t historyGeneration;
  };
  struct DirectoryFilterState
  {
    std::string path;
    KODI::PLAYLIST::CSmartPlaylist filter;
    bool enabled{false};
    std::unique_ptr<CFileItemList> result;
  };
  bool ResolveDirectoryFilter(const std::string& path,
                              const CFileItemList& items,
                              bool updateFilterPath,
                              const ParentNavigation* parent,
                              DirectoryFilterState& state);
  static bool NeedsDirectoryFilterQuery(const DirectoryFilterState& state);
  static bool QueryDirectoryFilter(DirectoryFilterState& state, const AdvancedFilterQuery& query);
  bool PrepareDirectoryFilter(const std::string& path,
                              const CFileItemList& items,
                              bool updateFilterPath,
                              const ParentNavigation* parent,
                              DirectoryFilterState& state);
  bool IsCurrentDirectoryUpdate(const DirectoryUpdate& update) const;
  bool PublishDirectory(const DirectoryUpdate& update,
                        CFileItemList& preparedItems,
                        bool updateFilterPath,
                        const ParentNavigation* parent = nullptr,
                        const CDirectoryHistory* resetHistory = nullptr,
                        bool preserveTextFilter = false,
                        DirectoryFilterState* acceptedFilter = nullptr);

  struct PlaybackListing
  {
    std::string path;
    uint64_t generation;
  };
  struct ForegroundDirectoryRequest;
  static std::vector<std::weak_ptr<ForegroundDirectoryRequest>> s_foregroundDirectoryRequests;
  std::shared_ptr<ForegroundDirectoryRequest> m_foregroundDirectoryRequest;
  void CancelForegroundDirectoryRequest(
      std::source_location origin = std::source_location::current());
  bool HasForegroundDirectoryCapacity();
  bool QueueForegroundDirectoryAttempt(const std::shared_ptr<ForegroundDirectoryRequest>& request);
  void CompleteForegroundNavigation(const CGUIMessage& message);
  bool QueueForegroundFilterPreparation(
      const std::shared_ptr<ForegroundDirectoryRequest>& request, AdvancedFilterQuery query);
  void PublishForegroundNavigation(const std::shared_ptr<ForegroundDirectoryRequest>& request);
  void HandleDirectoryUpdateFailure(const DirectoryUpdate& update);

  struct IndependentPluginRefresh;
  static std::weak_ptr<IndependentPluginRefresh> s_outstandingPluginRefresh;
  std::shared_ptr<IndependentPluginRefresh> m_independentPluginRefresh;
  bool BeginIndependentPluginRefresh(const std::string& path);
  void CompleteIndependentPluginRefresh(const CGUIMessage& message);
  void CancelDirectoryPreparation(
      std::source_location origin = std::source_location::current(),
      bool invalidateFilterEdit = true);
  bool HasRetainedPlaybackListing() const;
  struct AdvancedFilterRequest;
  std::shared_ptr<AdvancedFilterRequest> m_advancedFilterPending;
  std::shared_ptr<AdvancedFilterRequest> m_advancedFilterWorker;
  std::shared_ptr<CGUIListItem> m_advancedFilterEditToken;
  uint64_t m_advancedFilterEditGeneration{0};
  void StartAdvancedFilterPreparation();
  void CompleteAdvancedFilterPreparation(const CGUIMessage& message);
  bool ApplyFilterItems(const std::string& filter,
                        CFileItemList* advancedResult,
                        const KODI::PLAYLIST::CSmartPlaylist* proposedFilter);
  // A synchronous plugin context-menu builtin may admit an explicit message
  // refresh for this exact directory generation, without changing legacy waits.
  std::optional<uint64_t> m_contextMenuMessageGeneration;
  std::optional<uint64_t> m_publishedDirectoryGeneration;
  std::optional<PlaybackListing> m_retainedPlaybackListing;
  // A queued refresh belongs to this exact activation, not merely a window ID.
  std::shared_ptr<CGUIListItem> m_pendingPluginRefresh;
};
