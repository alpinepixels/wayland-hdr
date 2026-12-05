/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIMediaWindow.h"

#include "GUIInfoManager.h"

#include "ContextMenuManager.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "FileItemListModification.h"
#include "GUIPassword.h"
#include "GUIUserMessages.h"
#include "PartyModeManager.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "addons/AddonManager.h"
#include "addons/PluginSource.h"
#include "addons/addoninfo/AddonType.h"
#include "application/Application.h"
#include "messaging/ApplicationMessenger.h"
#include "network/NetworkFileItemClassify.h"
#include "playlists/PlayListFileItemClassify.h"
#if defined(TARGET_ANDROID)
#include "platform/android/activity/XBMCApp.h"
#endif
#include "dialogs/GUIDialogBusy.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogMediaFilter.h"
#include "dialogs/GUIDialogProgress.h"
#include "dialogs/GUIDialogSmartPlaylistEditor.h"
#include "filesystem/FileDirectoryFactory.h"
#include "filesystem/MultiPathDirectory.h"
#include "filesystem/PluginDirectory.h"
#include "filesystem/SmartPlaylistDirectory.h"
#include "filesystem/VirtualDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIEditControl.h"
#include "guilib/GUIKeyboardFactory.h"
#include "guilib/GUIWindowManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "interfaces/generic/ScriptInvocationManager.h"
#include "jobs/JobManager.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "music/MusicFileItemClassify.h"
#include "music/tags/MusicInfoTag.h"
#include "network/Network.h"
#include "playlists/PlayList.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "storage/MediaManager.h"
#include "threads/Event.h"
#include "utils/FileUtils.h"
#include "utils/LabelFormatter.h"
#include "utils/SortUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "view/GUIViewState.h"

#include <algorithm>

#define CONTROL_BTNVIEWASICONS       2
#define CONTROL_BTNSORTBY            3
#define CONTROL_BTNSORTASC           4
#define CONTROL_BTN_FILTER          19

#define CONTROL_LABELFILES          12

#define PROPERTY_PATH_DB            "path.db"
#define PROPERTY_SORT_ORDER         "sort.order"
#define PROPERTY_SORT_ASCENDING     "sort.ascending"

#define PLUGIN_REFRESH_DELAY 200

using namespace ADDON;
using namespace KODI;
using namespace KODI::MESSAGING;
using namespace std::chrono_literals;

// Foreground acquisition has the same private result ownership as retained
// refresh. The owner may revoke a request without joining its worker. Only the
// private request and its completion event cross the job boundary.
struct CGUIMediaWindow::ForegroundDirectoryRequest
{
  ForegroundDirectoryRequest(std::unique_ptr<XFILE::CVirtualDirectory> directory,
                             const CURL& url,
                             bool useDir,
                             bool keepImpl,
                             int windowId)
    : request(std::move(directory), url, useDir, keepImpl, true), windowId(windowId)
  {
  }

  void Cancel(std::source_location origin = std::source_location::current())
  {
    CLog::Log(LOGDEBUG, "OWNERSHIP directory_cancel window={} request={} generation={} origin={}:{}",
              windowId, navigation ? navigation->identity : 0,
              navigation ? navigation->generation : 0, origin.function_name(), origin.line());
    cancelled.store(true);
    request.Cancel();
    if (navigation && navigation->continuation)
      navigation->continuation->Cancel();
    if (navigation && navigation->rootRequest)
      navigation->rootRequest->Cancel();
    completed.Set();
  }

  struct PreparedPublication
  {
    CFileItemList items;
    DirectoryFilterState filter;
    std::optional<CDirectoryHistory> history;
    std::unique_ptr<XFILE::CDirectoryCache::PendingWrite> cacheWrite;
    std::unique_ptr<CFileItemList> diskWrite;
    std::chrono::steady_clock::duration finalizeDuration{};
    bool filterSuccess{false};
  };

  struct Navigation
  {
    std::shared_ptr<CGUIListItem> token{std::make_shared<CFileItem>()};
    std::weak_ptr<CGUIWindow> window;
    std::string path;
    std::string previousPath;
    std::string acquisitionPath;
    uint64_t identity{0};
    uint64_t generation{0};
    uint64_t filterGeneration{0};
    uint64_t historyGeneration{0};
    bool updateFilterPath{true};
    bool restoreControls{false};
    ForegroundRefresh refresh{ForegroundRefresh::NONE};
    bool recoverRoot{false};
    bool recordFilteredOrigin{false};
    std::optional<ParentNavigation> parent;
    // Root discovery and target acquisition share one admission and cancellation.
    std::unique_ptr<XFILE::CGetDirectoryItems> rootRequest;
    std::unique_ptr<CFileItemList> rootItems;
    std::unique_ptr<CFileItem> directory;
    std::unique_ptr<CFileItem> searchResult;
    // The owner installs the continuation only after the first worker retires.
    std::unique_ptr<XFILE::CGetDirectoryItems> continuation;
    std::string continuationPath;
    unsigned int attempt{0};
    unsigned int phaseAttempt{0};
    // After retrieval/finalization, only this private candidate can reach publication.
    std::unique_ptr<PreparedPublication> publication;
    // The job produces these fields privately, before sending completion.
    std::unique_ptr<CFileItemList> diskItems;
    bool slow{false};
  };
  std::unique_ptr<Navigation> navigation;
  XFILE::CGetDirectoryItems request;
  XFILE::CGetDirectoryItems& ActiveRequest()
  {
    return navigation && navigation->continuation ? *navigation->continuation : request;
  }
  bool WasCancelled() { return cancelled.load() || ActiveRequest().WasCancelled(); }
  std::atomic_bool cancelled{false};
  CEvent completed{true};
  const int windowId;
  // Logical cancellation does not release physical job admission.
  std::atomic_bool workerRetired{true};
};

std::vector<std::weak_ptr<CGUIMediaWindow::ForegroundDirectoryRequest>>
    CGUIMediaWindow::s_foregroundDirectoryRequests;

// One admitted retained-list refresh across the video navigation registrations.
// The job owns the private request, never a window. The owner alone accesses the
// weak admission slot and the per-window token. The job manager drains workers
// before GUI service destruction; cancellation wakes plugin result waits.
struct CGUIMediaWindow::IndependentPluginRefresh
{
  std::shared_ptr<CGUIListItem> token{std::make_shared<CFileItem>()};
  std::string path;
  uint64_t generation{0};
  uint64_t filterGeneration{0};
  uint64_t historyGeneration{0};
  std::unique_ptr<XFILE::CGetDirectoryItems> request;
  std::unique_ptr<CFileItemList> diskItems;
  bool slow{false};
};

std::weak_ptr<CGUIMediaWindow::IndependentPluginRefresh>
    CGUIMediaWindow::s_outstandingPluginRefresh;

struct CGUIMediaWindow::AdvancedFilterRequest
{
  std::shared_ptr<CGUIListItem> token{std::make_shared<CFileItem>()};
  std::weak_ptr<CGUIWindow> window;
  std::string draft;
  std::string path;
  std::string filterPath;
  uint64_t directoryGeneration{0};
  uint64_t filterGeneration{0};
  uint64_t historyGeneration{0};
  AdvancedFilterQuery query;
  std::unique_ptr<CFileItemList> result;
};

CGUIMediaWindow::CGUIMediaWindow(int id, const char *xmlFile)
    : CGUIWindow(id, xmlFile)
{
  m_loadType = KEEP_IN_MEMORY;
  m_vecItems = new CFileItemList;
  m_unfilteredItems = new CFileItemList;
  m_vecItems->SetPath("?");
  m_iLastControl = -1;
  m_canFilterAdvanced = false;

  m_guiState.reset(CGUIViewState::GetViewState(GetID(), *m_vecItems));
}

CGUIMediaWindow::~CGUIMediaWindow()
{
  CancelDirectoryPreparation();
  delete m_vecItems;
  delete m_unfilteredItems;
}

bool CGUIMediaWindow::Load(TiXmlElement *pRootElement)
{
  bool retVal = CGUIWindow::Load(pRootElement);

  if (!retVal)
    return false;

  // configure our view control
  m_viewControl.Reset();
  m_viewControl.SetParentWindow(GetID());
  TiXmlElement *element = pRootElement->FirstChildElement("views");
  if (element && element->FirstChild())
  { // format is <views>50,29,51,95</views>
    const std::string &allViews = element->FirstChild()->ValueStr();
    std::vector<std::string> views = StringUtils::Split(allViews, ",");
    for (std::vector<std::string>::const_iterator i = views.begin(); i != views.end(); ++i)
    {
      int controlID = atol(i->c_str());
      CGUIControl *control = GetControl(controlID);
      if (control && control->IsContainer())
        m_viewControl.AddView(control);
    }
  }
  m_viewControl.SetViewControlID(CONTROL_BTNVIEWASICONS);

  return true;
}

void CGUIMediaWindow::OnWindowLoaded()
{
  SendMessage(GUI_MSG_SET_TYPE, CONTROL_BTN_FILTER, CGUIEditControl::INPUT_TYPE_FILTER);
  CGUIWindow::OnWindowLoaded();
  SetupShares();
}

void CGUIMediaWindow::OnWindowUnload()
{
  CancelDirectoryPreparation();
  CGUIWindow::OnWindowUnload();
  m_viewControl.Reset();
  m_pendingPluginRefresh.reset();
  m_publishedDirectoryGeneration.reset();
  if (m_retainedPlaybackListing)
    ClearFileItems();
}

CFileItemPtr CGUIMediaWindow::GetCurrentListItem(int offset)
{
  int item = m_viewControl.GetSelectedItem();
  if (!m_vecItems->Size() || item < 0)
    return CFileItemPtr();
  item = (item + offset) % m_vecItems->Size();
  if (item < 0) item += m_vecItems->Size();
  return m_vecItems->Get(item);
}

bool CGUIMediaWindow::OnAction(const CAction &action)
{
  if (action.GetID() == ACTION_PARENT_DIR)
  {
    GoParentFolder();
    return true;
  }

  if (CGUIWindow::OnAction(action))
    return true;

  if (action.GetID() == ACTION_FILTER)
    return Filter();

  // live filtering
  if (action.GetID() == ACTION_FILTER_CLEAR)
  {
    CGUIMessage message(GUI_MSG_NOTIFY_ALL, GetID(), 0, GUI_MSG_FILTER_ITEMS);
    message.SetStringParam("");
    OnMessage(message);
    return true;
  }

  if (action.GetID() == ACTION_BACKSPACE)
  {
    CGUIMessage message(GUI_MSG_NOTIFY_ALL, GetID(), 0, GUI_MSG_FILTER_ITEMS, 2); // 2 for delete
    OnMessage(message);
    return true;
  }

  if (action.GetID() >= ACTION_FILTER_SMS2 && action.GetID() <= ACTION_FILTER_SMS9)
  {
    std::string filter = std::to_string(action.GetID() - ACTION_FILTER_SMS2 + 2);
    CGUIMessage message(GUI_MSG_NOTIFY_ALL, GetID(), 0, GUI_MSG_FILTER_ITEMS, 1); // 1 for append
    message.SetStringParam(filter);
    OnMessage(message);
    return true;
  }

  return false;
}

bool CGUIMediaWindow::OnBack(int actionID)
{
  CURL filterUrl(m_strFilterPath);
  if (actionID == ACTION_NAV_BACK &&
      !m_vecItems->IsVirtualDirectoryRoot() &&
      !URIUtils::PathEquals(m_vecItems->GetPath(), GetRootPath(), true) &&
     (!URIUtils::PathEquals(m_vecItems->GetPath(), m_startDirectory, true) || (m_canFilterAdvanced && filterUrl.HasOption("filter"))))
  {
    if (GoParentFolder())
      return true;
  }
  return CGUIWindow::OnBack(actionID);
}

bool CGUIMediaWindow::OnMessage(CGUIMessage& message)
{
  switch ( message.GetMessage() )
  {
  case GUI_MSG_WINDOW_DEINIT:
  {
    m_iLastControl = GetFocusedControlID();
    CGUIWindow::OnMessage(message);

    // A retained playback listing owns its basic filter as well as its items.
    // Ordinary deinitialization still retires the filter path and advanced state.
    if (!HasRetainedPlaybackListing())
    {
      if (m_canFilterAdvanced)
      {
        m_canFilterAdvanced = false;
        m_filter.Reset();
      }
      m_strFilterPath.clear();
    }

    // Fullscreen playback temporarily releases the controls, not a completed
    // plugin listing. All ordinary deinitializations still retire the listing.
    if (HasRetainedPlaybackListing())
    {
      m_viewControl.Clear();
      // Keep file data, not list-item render layouts or their resources.
      for (CFileItemList* list : {m_vecItems, m_unfilteredItems})
      {
        list->FreeMemory();
        for (const auto& item : *list)
          item->FreeMemory();
      }
    }
    else
      ClearFileItems();
    return true;
  }
    break;

  case GUI_MSG_CLICKED:
    {
      int iControl = message.GetSenderId();
      if (iControl == CONTROL_BTNVIEWASICONS)
      {
        // view as control could be a select button
        int viewMode = 0;
        const CGUIControl *control = GetControl(CONTROL_BTNVIEWASICONS);
        if (control && control->GetControlType() != CGUIControl::GUICONTROL_BUTTON)
        {
          CGUIMessage msg(GUI_MSG_ITEM_SELECTED, GetID(), CONTROL_BTNVIEWASICONS);
          OnMessage(msg);
          viewMode = m_viewControl.GetViewModeNumber(msg.GetParam1());
        }
        else
          viewMode = m_viewControl.GetNextViewMode();

        if (m_guiState)
          m_guiState->SaveViewAsControl(viewMode);

        UpdateButtons();
        return true;
      }
      else if (iControl == CONTROL_BTNSORTASC) // sort asc
      {
        if (m_guiState)
          m_guiState->SetNextSortOrder();
        UpdateFileList();
        return true;
      }
      else if (iControl == CONTROL_BTNSORTBY) // sort by
      {
        if (m_guiState.get() && m_guiState->ChooseSortMethod())
          UpdateFileList();
        return true;
      }
      else if (iControl == CONTROL_BTN_FILTER)
        return Filter(false);
      else if (m_viewControl.HasControl(iControl))  // list/thumb control
      {
        int iItem = m_viewControl.GetSelectedItem();
        int iAction = message.GetParam1();
        if (iItem < 0) break;
        if (iAction == ACTION_SELECT_ITEM || iAction == ACTION_MOUSE_LEFT_CLICK)
        {
          OnSelect(iItem);
        }
        else if (iAction == ACTION_CONTEXT_MENU || iAction == ACTION_MOUSE_RIGHT_CLICK)
        {
          OnPopupMenu(iItem);
          return true;
        }
      }
    }
    break;

  case GUI_MSG_SETFOCUS:
    {
      if (m_viewControl.HasControl(message.GetControlId()) && m_viewControl.GetCurrentControl() != message.GetControlId())
      {
        m_viewControl.SetFocused();
        return true;
      }
    }
    break;

  case GUI_MSG_NOTIFY_ALL:
    { // Message is received even if this window is inactive
      if (message.GetParam1() == GUI_MSG_WINDOW_RESET)
      {
        m_vecItems->SetPath("?");
        return true;
      }
      else if ( message.GetParam1() == GUI_MSG_REFRESH_THUMBS )
      {
        for (int i = 0; i < m_vecItems->Size(); i++)
          m_vecItems->Get(i)->FreeMemory(true);
        break;  // the window will take care of any info images
      }
      else if (message.GetParam1() == GUI_MSG_REMOVED_MEDIA)
      {
        if ((m_vecItems->IsVirtualDirectoryRoot() ||
             m_vecItems->IsSourcesPath()) && IsActive())
        {
          int iItem = m_viewControl.GetSelectedItem();
          Refresh();
          m_viewControl.SetSelectedItem(iItem);
        }
        else if (m_vecItems->IsRemovable())
        { // check that we have this removable share still
          if (!m_rootDir.IsInSource(m_vecItems->GetPath()))
          { // don't have this share any more
            if (IsActive()) Update("");
            else
            {
              m_history.ClearPathHistory();
              m_vecItems->SetPath("");
            }
          }
        }

        return true;
      }
      else if (message.GetParam1()==GUI_MSG_UPDATE_SOURCES)
      { // State of the sources changed, so update our view
        if ((m_vecItems->IsVirtualDirectoryRoot() ||
             m_vecItems->IsSourcesPath()) && IsActive())
        {
          if (m_vecItemsUpdating)
          {
            CLog::Log(LOGWARNING, "CGUIMediaWindow::OnMessage - updating in progress");
            return true;
          }
          CUpdateGuard ug(m_vecItemsUpdating);
          int iItem = m_viewControl.GetSelectedItem();
          Refresh(true);
          m_viewControl.SetSelectedItem(iItem);
        }
        return true;
      }
      else if (message.GetParam1()==GUI_MSG_UPDATE && IsActive())
      {
        // Preserve the nested-update exclusion after foreground admission has
        // returned to the event loop. An add-on must not replace its own request.
        if (m_vecItemsUpdating ||
            (m_foregroundDirectoryRequest && m_foregroundDirectoryRequest->navigation))
        {
          CLog::Log(LOGWARNING, "CGUIMediaWindow::OnMessage - updating in progress");
          return true;
        }
        if (g_application.IsStopping())
          return true;

        CUpdateGuard ug(m_vecItemsUpdating);
        if (message.GetNumStringParams())
        {
          // Prepare explicit plugin updates, including history resets, without
          // consuming the published history before the result is accepted.
          if (BeginForegroundMessageUpdate(message.GetStringParam(), true, true,
                                           message.GetParam2() != 0))
            return true;

          if (message.GetParam2()) // param2 is used for resetting the history
            SetHistoryForPath(message.GetStringParam());

          CFileItemList list(message.GetStringParam());
          list.RemoveDiscCache(GetID());
          Update(message.GetStringParam());
        }
        else if (!BeginForegroundMessageUpdate(m_vecItems->GetPath(), false, true))
          Refresh(true); // synchronous contract for non-admitted callers
      }
      else if (message.GetParam1()==GUI_MSG_UPDATE_ITEM && message.GetItem())
      {
        int flag = message.GetParam2();
        CFileItemPtr newItem = std::static_pointer_cast<CFileItem>(message.GetItem());

        if (IsActive() || (flag & GUI_MSG_FLAG_FORCE_UPDATE))
        {
          m_vecItems->UpdateItem(newItem.get());

          if (flag & GUI_MSG_FLAG_UPDATE_LIST)
          { // need the list updated as well
            UpdateFileList();
          }
        }
        else if (newItem)
        { // need to remove the disc cache
          CFileItemList items;
          items.SetPath(URIUtils::GetDirectory(newItem->GetPath()));

          const bool hasCacheFilename = newItem->HasProperty("cachefilename");
          const bool hasParentPath = newItem->HasProperty("ParentPath");

          // Use the stored cache file name
          if (hasCacheFilename)
            items.RemoveDiscCacheCRC(newItem->GetProperty("cachefilename").asString());

          if (hasParentPath)
            RemoveDiscCache(newItem->GetProperty("ParentPath").asString());

          // No stored cache file name or parent path, try the truncated item path as list path
          if (!hasCacheFilename && !hasParentPath)
            items.RemoveDiscCache(GetID());
        }
      }
      else if (message.GetParam1()==GUI_MSG_UPDATE_PATH)
      {
        if (IsActive())
        {
          if((message.GetStringParam() == m_vecItems->GetPath()) ||
             (m_vecItems->IsMultiPath() && XFILE::CMultiPathDirectory::HasPath(m_vecItems->GetPath(), message.GetStringParam())))
          {
            if (URIUtils::IsPlugin(m_vecItems->GetPath()) &&
                (m_vecItemsUpdating ||
                 (m_foregroundDirectoryRequest && m_foregroundDirectoryRequest->navigation)))
              return true;
            if (!BeginForegroundMessageUpdate(m_vecItems->GetPath(), false, false))
              Refresh();
          }
        }
      }
      else if (message.GetParam1() == GUI_MSG_FILTER_ITEMS && IsActive())
      {
        std::string filter = GetProperty("filter").asString();
        // check if this is meant for advanced filtering
        if (message.GetParam2() != 10)
        {
          if (message.GetParam2() == 1) // append
            filter += message.GetStringParam();
          else if (message.GetParam2() == 2)
          { // delete
            if (!filter.empty())
              filter.erase(filter.size() - 1);
          }
          else
            filter = message.GetStringParam();
        }
        OnFilterItems(filter);
        UpdateButtons();
        return true;
      }
      else
        return CGUIWindow::OnMessage(message);

      return true;
    }
    break;
  case GUI_MSG_PLAYBACK_STARTED:
  case GUI_MSG_PLAYBACK_ENDED:
  case GUI_MSG_PLAYBACK_STOPPED:
  case GUI_MSG_PLAYLIST_CHANGED:
  case GUI_MSG_PLAYLISTPLAYER_STOPPED:
  case GUI_MSG_PLAYLISTPLAYER_STARTED:
  case GUI_MSG_PLAYLISTPLAYER_CHANGED:
    { // send a notify all to all controls on this window
      CGUIMessage msg(GUI_MSG_NOTIFY_ALL, GetID(), 0, GUI_MSG_REFRESH_LIST);
      OnMessage(msg);
      break;
    }
  case GUI_MSG_CHANGE_VIEW_MODE:
    {
      int viewMode = 0;
      if (message.GetParam1())  // we have an id
        viewMode = m_viewControl.GetViewModeByID(message.GetParam1());
      else if (message.GetParam2())
        viewMode = m_viewControl.GetNextViewMode(message.GetParam2());

      if (m_guiState)
        m_guiState->SaveViewAsControl(viewMode);
      UpdateButtons();
      return true;
    }
    break;
  case GUI_MSG_CHANGE_SORT_METHOD:
    {
      if (m_guiState)
      {
        if (message.GetParam1())
          m_guiState->SetCurrentSortMethod(message.GetParam1());
        else if (message.GetParam2())
          m_guiState->SetNextSortMethod(message.GetParam2());
      }
      UpdateFileList();
      return true;
    }
    break;
  case GUI_MSG_CHANGE_SORT_DIRECTION:
    {
      if (m_guiState)
        m_guiState->SetNextSortOrder();
      UpdateFileList();
      return true;
    }
    break;
  case GUI_MSG_WINDOW_RESET:
    CancelDirectoryPreparation();
    break;
  case GUI_MSG_MEDIA_WINDOW_ADVANCED_FILTER_EDIT:
    if (OwnsAdvancedFilterEdit(message.GetItem()))
      BeginAdvancedFilterPreparation(message.GetStringParam());
    return true;
  case GUI_MSG_MEDIA_WINDOW_ADVANCED_FILTER_READY:
    CompleteAdvancedFilterPreparation(message);
    return true;
  case GUI_MSG_MEDIA_WINDOW_NAVIGATION_READY:
    CompleteForegroundNavigation(message);
    return true;
  case GUI_MSG_MEDIA_WINDOW_REFRESH_READY:
    CompleteIndependentPluginRefresh(message);
    return true;
  case GUI_MSG_MEDIA_WINDOW_REFRESH:
  {
    // A window ID can be reused, and navigation can run during an add-on call.
    // The message owns the token; only this activation may consume it.
    if (!m_pendingPluginRefresh || message.GetItem() != m_pendingPluginRefresh)
      return true;
    m_pendingPluginRefresh.reset();
    const uint64_t generation = m_directoryRequestGeneration;
    auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
    const auto window = manager.GetWindowShared(GetID());
    if (window.get() != this || !IsActive() || g_application.IsStopping() ||
        static_cast<uint64_t>(message.GetParam1AsI64()) != generation ||
        message.GetStringParam() != m_vecItems->GetPath())
      return true;

    if (message.GetParam2() && BeginIndependentPluginRefresh(m_vecItems->GetPath()))
      return true;
    if (!message.GetParam2() && BeginForegroundNavigation(m_vecItems->GetPath(), false, true))
      return true;

    if (Refresh() && generation + 1 == m_directoryRequestGeneration &&
        manager.IsWindowRegistered(window) && IsActive())
    {
      SetInitialVisibility();
      // A retained list already restored its selection. The refresh preserves
      // the current selection through the normal Update/history path.
      if (!message.GetParam2())
        RestoreControlStates();
      SetInitialVisibility();
    }
    return true;
  }
  case GUI_MSG_WINDOW_INIT:
    {
      if (GetID() == WINDOW_VIDEO_NAV)
      {
        CancelDirectoryPreparation();
        m_pendingPluginRefresh.reset();
        if (m_retainedPlaybackListing)
        {
          // PreviousWindow() deliberately sends WINDOW_INVALID as Param1.
          // The existing owner-side previous-window state identifies the origin.
          const int previousWindow = message.GetParam1() == WINDOW_INVALID
                                         ? CServiceBroker::GetGUI()
                                               ->GetInfoManager()
                                               .GetInfoProviders()
                                               .GetGUIControlsInfoProvider()
                                               .GetPreviousWindow()
                                         : message.GetParam1();
          if (!HasRetainedPlaybackListing() || previousWindow != WINDOW_FULLSCREEN_VIDEO ||
              message.GetNumStringParams() != 0 || g_application.IsStopping())
            ClearFileItems();
        }
      }
      if (m_vecItems->GetPath() == "?")
        m_vecItems->SetPath("");

      std::string dir = message.GetStringParam(0);
      const std::string& ret = message.GetStringParam(1);
      const std::string& swap = message.GetStringParam(message.GetNumStringParams() - 1);
      const bool returning = StringUtils::EqualsNoCase(ret, "return");
      const bool replacing = StringUtils::EqualsNoCase(swap, "replace");

      if (!dir.empty())
      {
        // ensure our directory is valid
        dir = GetStartFolder(dir);
        bool resetHistory = false;
        if (!returning || !URIUtils::PathEquals(dir, m_startDirectory, true))
        { // we're not returning to the same path, so set our directory to the requested path
          m_vecItems->SetPath(dir);
          resetHistory = true;
        }
        else if (m_vecItems->GetPath().empty() && URIUtils::PathEquals(dir, m_startDirectory, true))
          m_vecItems->SetPath(dir);

        // check for network up
        if (URIUtils::IsRemote(m_vecItems->GetPath()) && !WaitForNetwork())
        {
          m_vecItems->SetPath("");
          resetHistory = true;
        }
        if (resetHistory)
        {
          m_vecItems->RemoveDiscCache(GetID());
          // only compute the history for the provided path if "return" is not defined
          // (otherwise the root level for the path will be added by default to the path history
          // and we won't be able to move back to the path we came from)
          if (!returning)
            SetHistoryForPath(m_vecItems->GetPath());
        }
      }
      if (message.GetParam1() != WINDOW_INVALID)
      {
        // if this is the first time to this window - make sure we set the root path
        // if "return" is defined make sure we set the startDirectory to the directory we are
        // moving to (so that we can move back to where we were onBack). If we are activating
        // the same window but with a different path, do nothing - we are simply adding to the
        // window history. Note that if the window is just being replaced, the start directory
        // also needs to be set as the manager has just popped the previous window.
        if (message.GetParam1() != message.GetParam2() || replacing)
          m_startDirectory = returning ? dir : GetRootPath();
      }
      if (message.GetParam2() == PLUGIN_REFRESH_DELAY)
      {
        Refresh();
        SetInitialVisibility();
        RestoreControlStates();
        SetInitialVisibility();
        return true;
      }

      // Prevent the default CGUIWindow::OnMessage handler from running
      // (which would call OnInitWindow -> Update -> GetDirectory) when the
      // application is already shutting down.
      if (g_application.IsStopping())
        return true;
    }
    break;
  }

  return CGUIWindow::OnMessage(message);
}

/*!
 * \brief Updates the states
 *
 * This updates the states (enable, disable, visible...) of the controls defined
 * by this window.
 *
 * \note Override this function in a derived class to add new controls
 */
void CGUIMediaWindow::UpdateButtons()
{
  if (m_guiState)
  {
    // Update sorting controls
    if (m_guiState->GetSortOrder() == SortOrder::NONE)
    {
      CONTROL_DISABLE(CONTROL_BTNSORTASC);
    }
    else
    {
      CONTROL_ENABLE(CONTROL_BTNSORTASC);
      SET_CONTROL_SELECTED(GetID(), CONTROL_BTNSORTASC,
                           m_guiState->GetSortOrder() != SortOrder::ASCENDING);
    }

    // Update list/thumb control
    m_viewControl.SetCurrentView(m_guiState->GetViewAsControl());

    // Update sort by button
    if (!m_guiState->HasMultipleSortMethods())
      CONTROL_DISABLE(CONTROL_BTNSORTBY);
    else
      CONTROL_ENABLE(CONTROL_BTNSORTBY);

    std::string sortLabel =
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(550),
                            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                                m_guiState->GetSortMethodLabel()));
    SET_CONTROL_LABEL(CONTROL_BTNSORTBY, sortLabel);
  }

  std::string items =
      StringUtils::Format("{} {}", m_vecItems->GetObjectCount(),
                          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(127));
  SET_CONTROL_LABEL(CONTROL_LABELFILES, items);

  SET_CONTROL_LABEL2(CONTROL_BTN_FILTER, GetProperty("filter").asString());
}

void CGUIMediaWindow::ClearFileItems()
{
  CancelDirectoryPreparation();
  m_retainedPlaybackListing.reset();
  m_publishedDirectoryGeneration.reset();
  m_pendingPluginRefresh.reset();
  m_viewControl.Clear();
  m_vecItems->Clear();
  m_unfilteredItems->Clear();
}

/*!
 * \brief Sort file items
 *
 * This sorts file items based on the sort method and sort order provided by
 * guiViewState.
 */
void CGUIMediaWindow::SortItems(CFileItemList &items)
{
  std::unique_ptr<CGUIViewState> guiState(CGUIViewState::GetViewState(GetID(), items));

  if (guiState)
  {
    SortDescription sorting = guiState->GetSortMethod();
    sorting.sortOrder = guiState->GetSortOrder();
    // If the sort method is "sort by playlist" and we have a specific
    // sort order available we can use the specified sort order to do the sorting
    // We do this as the new SortBy methods are a superset of the SORT_METHOD methods, thus
    // not all are available. This may be removed once SORT_METHOD_* have been replaced by
    // SortBy.
    if ((sorting.sortBy == SortBy::PLAYLIST_ORDER) && items.HasProperty(PROPERTY_SORT_ORDER))
    {
      SortBy sortBy = (SortBy)items.GetProperty(PROPERTY_SORT_ORDER).asInteger();
      if (sortBy != SortBy::NONE && sortBy != SortBy::PLAYLIST_ORDER &&
          sortBy != SortBy::PROGRAM_COUNT)
      {
        sorting.sortBy = sortBy;
        sorting.sortOrder = items.GetProperty(PROPERTY_SORT_ASCENDING).asBoolean()
                                ? SortOrder::ASCENDING
                                : SortOrder::DESCENDING;
        const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
        sorting.sortAttributes =
            settings->GetBool(CSettings::SETTING_FILELISTS_IGNORETHEWHENSORTING)
                ? SortAttributeIgnoreArticle
                : SortAttributeNone;

        // if the sort order is descending, we need to switch the original sort order, as we assume
        // in CGUIViewState::AddPlaylistOrder that SortBy::PLAYLIST_ORDER is ascending.
        if (guiState->GetSortOrder() == SortOrder::DESCENDING)
          sorting.sortOrder = sorting.sortOrder == SortOrder::DESCENDING ? SortOrder::ASCENDING
                                                                         : SortOrder::DESCENDING;
      }
    }

    items.Sort(sorting);
  }
}

/*!
 * \brief Formats item labels
 *
 * This is based on the formatting provided by guiViewState.
 */
void CGUIMediaWindow::FormatItemLabels(CFileItemList &items, const LABEL_MASKS &labelMasks)
{
  CLabelFormatter fileFormatter(labelMasks.m_strLabelFile, labelMasks.m_strLabel2File);
  CLabelFormatter folderFormatter(labelMasks.m_strLabelFolder, labelMasks.m_strLabel2Folder);
  for (int i=0; i<items.Size(); ++i)
  {
    CFileItemPtr pItem=items[i];

    if (pItem->IsLabelPreformatted())
      continue;

    if (pItem->IsFolder())
      folderFormatter.FormatLabels(pItem.get());
    else
      fileFormatter.FormatLabels(pItem.get());
  }

  if (items.GetSortMethod() == SortBy::LABEL)
    items.ClearSortState();
}

/*!
 * \brief Format and sort file items
 *
 * Prepares and adds the fileitems to list/thumb panel
 */
void CGUIMediaWindow::FormatAndSort(CFileItemList &items)
{
  std::unique_ptr<CGUIViewState> viewState(CGUIViewState::GetViewState(GetID(), items));

  if (viewState)
  {
    LABEL_MASKS labelMasks;
    viewState->GetSortMethodLabelMasks(labelMasks);
    FormatItemLabels(items, labelMasks);

    items.Sort(viewState->GetSortMethod().sortBy, viewState->GetSortOrder(), viewState->GetSortMethod().sortAttributes);
  }
}

/*!
 * \brief Overwrite to fill fileitems from a source
 *
 * \param[in] strDirectory Path to read
 * \param[out] items Fill with items specified in \e strDirectory
 * \return false if given directory not present
 */
bool CGUIMediaWindow::GetDirectory(const std::string &strDirectory, CFileItemList &items)
{
  const uint64_t requestGeneration = m_directoryRequestGeneration;
  const uint64_t filterGeneration = m_filterGeneration;
  const uint64_t historyGeneration = m_history.GetGeneration();
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || g_application.IsStopping())
    return false;
  const auto window = gui->GetWindowManager().GetWindowShared(GetID());
  const auto current = [&]
  {
    return !g_application.IsStopping() && gui == CServiceBroker::GetGUI() &&
           requestGeneration == m_directoryRequestGeneration &&
           filterGeneration == m_filterGeneration && historyGeneration == m_history.GetGeneration() &&
           (!window || gui->GetWindowManager().IsWindowRegistered(window));
  };
  if (!RetrieveDirectoryItems(strDirectory, items) || !current())
    return false;
  const auto continuation = GetDirectoryContinuation(items);
  if (!current())
    return false;
  if (continuation)
  {
    if (continuation->empty() || *continuation == strDirectory)
      return false;
    CFileItemList next;
    if (!RetrieveDirectoryItems(*continuation, next) || !current() ||
        GetDirectoryContinuation(next) || !current())
      return false;
    items.Assign(next);
    return FinalizeRetrievedDirectory(*continuation, items);
  }
  return FinalizeRetrievedDirectory(strDirectory, items);
}

bool CGUIMediaWindow::RetrieveDirectoryItems(const std::string& strDirectory, CFileItemList& items)
{
  const uint64_t requestGeneration = m_directoryRequestGeneration;
  const uint64_t filterGeneration = m_filterGeneration;
  const uint64_t historyGeneration = m_history.GetGeneration();
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || g_application.IsStopping())
    return false;
  const auto window = gui->GetWindowManager().GetWindowShared(GetID());
  CURL pathToUrl(strDirectory);
  CLog::Log(LOGDEBUG, "CGUIMediaWindow::GetDirectory ({})", CURL::GetRedacted(strDirectory));
  CLog::Log(LOGDEBUG, "  ParentPath = [{}]",
            CURL::GetRedacted(m_history.GetParentPath(strDirectory)));

  if (pathToUrl.IsProtocol("plugin") && !pathToUrl.GetHostName().empty())
    CServiceBroker::GetAddonMgr().UpdateLastUsed(pathToUrl.GetHostName());

  // see if we can load a previously cached folder
  CFileItemList cachedItems(strDirectory);
  if (!strDirectory.empty() && cachedItems.Load(GetID()))
  {
    items.Assign(cachedItems);
  }
  else
  {
    auto start = std::chrono::steady_clock::now();

    if (strDirectory.empty())
      SetupShares();

    bool cancelled = false;
    auto dirItems = GetDirectoryItems(pathToUrl, UseFileDirectories(), &cancelled);
    if (!dirItems)
    {
      if (cancelled && requestGeneration == m_directoryRequestGeneration &&
          filterGeneration == m_filterGeneration && historyGeneration == m_history.GetGeneration())
        m_directoryCancellationGeneration = requestGeneration;
      return false;
    }

    // Disk cache publication, like memory cache publication, belongs to the
    // accepting window owner and not to the private retrieval worker.
    if (g_application.IsStopping() || gui != CServiceBroker::GetGUI() ||
        requestGeneration != m_directoryRequestGeneration ||
        filterGeneration != m_filterGeneration || historyGeneration != m_history.GetGeneration() ||
        !gui->GetWindowManager().IsWindowRegistered(window))
      return false;

    // assign fetched directory items
    items.Assign(*dirItems);

    // took over a second, and not normally cached, so cache it
    auto end = std::chrono::steady_clock::now();
    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

    if (duration.count() > 1000 && items.CacheToDiscIfSlow())
      items.Save(GetID());

  }

  return true;
}

bool CGUIMediaWindow::FinalizeRetrievedDirectory(const std::string& strDirectory,
                                                 CFileItemList& items,
                                                 const std::string* parentItemPath)
{
  const std::string strParentPath =
      parentItemPath ? *parentItemPath : m_history.GetParentPath(strDirectory);
  std::unique_ptr<CGUIViewState> viewState(CGUIViewState::GetViewState(GetID(), items));

  bool bHideParent = false;

  if (viewState && viewState->HideParentDirItems())
    bHideParent = true;
  if (items.GetPath() == GetRootPath())
    bHideParent = true;

  if (!bHideParent)
  {
    CFileItemPtr pItem(new CFileItem(".."));
    pItem->SetPath(strParentPath);
    pItem->SetFolder(true);
    pItem->SetIsShareOrDrive(false);
    items.AddFront(pItem, 0);
  }

  ExcludeDirectoryItems(items);
  return true;
}

void CGUIMediaWindow::ExcludeDirectoryItems(CFileItemList& items) const
{
  int iWindow = GetID();
  std::vector<std::string> regexps;

  //! @todo Do we want to limit the directories we apply the video ones to?
  if (iWindow == WINDOW_VIDEO_NAV)
    regexps = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_videoExcludeFromListingRegExps;
  if (iWindow == WINDOW_MUSIC_NAV)
    regexps = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_audioExcludeFromListingRegExps;
  if (iWindow == WINDOW_PICTURES)
    regexps = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_pictureExcludeFromListingRegExps;

  if (!regexps.empty())
  {
    KODI::REGEXP::RegExpCache cache;
    for (int i=0; i < items.Size();)
    {
      if (CUtil::ExcludeFileOrFolder(items[i]->GetPath(), regexps, &cache))
        items.Remove(i);
      else
        i++;
    }
  }
}

bool CGUIMediaWindow::Update(const std::string &strDirectory, bool updateFilterPath /* = true */)
{
  CGUIWindow::ScopedDispatch dispatch(*this);
  //! @todo OnInitWindow calls Update() before window path has been set properly.
  if (strDirectory == "?")
    return false;

  // The path to load. Empty string is used in various places to denote root, so translate to the
  // real root path first
  const std::string path = strDirectory.empty() ? GetRootPath() : strDirectory;
  CancelDirectoryPreparation();
  const uint64_t requestGeneration = ++m_directoryRequestGeneration;
  const uint64_t filterGeneration = m_filterGeneration;
  auto registeredWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindowShared(GetID());
  // stores the selected item in history
  SaveSelectedItemInHistory();
  const uint64_t historyGeneration = m_history.GetGeneration();

  const std::string previousPath = m_vecItems->GetPath();
  const DirectoryUpdate update{path, previousPath, std::move(registeredWindow), requestGeneration,
                               filterGeneration, historyGeneration};

  // check if the path contains a filter and temporarily remove it
  // so that the retrieved list of items is unfiltered
  std::string pathNoFilter = path;
  if (CanContainFilter(pathNoFilter) && CURL(pathNoFilter).HasOption("filter"))
    pathNoFilter = RemoveParameterFromPath(pathNoFilter, "filter");

  CFileItemList preparedItems;
  if (!GetDirectory(pathNoFilter, preparedItems))
  {
    if (!IsCurrentDirectoryUpdate(update) || filterGeneration != m_filterGeneration ||
        historyGeneration != m_history.GetGeneration())
      return false;
    if (m_directoryCancellationGeneration == requestGeneration)
      return false;

    HandleDirectoryUpdateFailure(update);

    // Return false to be able to eg. show
    // an error message.
    return false;
  }

  return PublishDirectory(update, preparedItems, updateFilterPath);
}

void CGUIMediaWindow::HandleDirectoryUpdateFailure(const DirectoryUpdate& update)
{
  CLog::Log(LOGERROR, "CGUIMediaWindow::GetDirectory({}) failed", CURL(update.path).GetRedacted());
  if (URIUtils::PathEquals(update.path, GetRootPath()))
    return;
  // Synchronous callers retain their successful-publication return contract.
  // Independently admitted navigation never enters this legacy recovery path.
  if (URIUtils::PathEquals(update.path, update.previousPath))
    Update("");
  else
    Update(m_history.RemoveParentPath());
}

bool CGUIMediaWindow::IsCurrentDirectoryUpdate(const DirectoryUpdate& update) const
{
  auto* gui = CServiceBroker::GetGUI();
  return gui && update.requestGeneration == m_directoryRequestGeneration &&
         gui->GetWindowManager().IsWindowRegistered(update.window);
}

bool CGUIMediaWindow::PublishDirectory(const DirectoryUpdate& update,
                                      CFileItemList& preparedItems,
                                      bool updateFilterPath,
                                      const ParentNavigation* parent,
                                      const CDirectoryHistory* resetHistory,
                                      bool preserveTextFilter,
                                      DirectoryFilterState* acceptedFilter)
{
  // The result owns no publication authority. The exact registered window and
  // request/filter/history generations authorize all owner-side publication.
  const auto isCurrent = [&] { return IsCurrentDirectoryUpdate(update); };
  const auto& path = update.path;
  const auto& previousPath = update.previousPath;
  const auto requestGeneration = update.requestGeneration;
  const auto filterGeneration = update.filterGeneration;
  if (g_application.IsStopping() || !isCurrent() || filterGeneration != m_filterGeneration ||
      update.historyGeneration != m_history.GetGeneration())
    return false;

  DirectoryFilterState preparedFilter;
  if (acceptedFilter)
    preparedFilter = std::move(*acceptedFilter);
  else if (!PrepareDirectoryFilter(path, preparedItems, updateFilterPath, parent, preparedFilter))
  {
    CLog::Log(LOGDEBUG, "OWNERSHIP inherited_directory_filter rejected generation={}",
              requestGeneration);
    return false;
  }
  // The query (or its factory) may have dispatched nested work. Never accept a
  // candidate against a changed registration, directory, filter or history.
  if (g_application.IsStopping() || !isCurrent() || filterGeneration != m_filterGeneration ||
      update.historyGeneration != m_history.GetGeneration())
    return false;
  CancelDirectoryPreparation();
  if (g_application.IsStopping() || !isCurrent() || filterGeneration != m_filterGeneration ||
      update.historyGeneration != m_history.GetGeneration())
    return false;

  // A reset history is derived from the exact live generation and is accepted
  // at the same publication boundary as the replacement listing.
  if (resetHistory)
    m_history = *resetHistory;

  // Only an accepted parent publication may consume the planned history entries.
  // Finalization already used the projected parent item, without mutating history.
  if (parent)
  {
    for (std::size_t i = 0; i < parent->historyPops; ++i)
      m_history.RemoveParentPath();
  }

  const bool replaceListing = preparedItems.GetReplaceListing();
  for (const auto& item : preparedItems)
    item->SetProperty("ParentPath", previousPath);
  m_vecItems->Assign(preparedItems);
  ApplyAcceptedDirectoryState(*m_vecItems);
  m_guiState.reset(CGUIViewState::GetViewState(GetID(), *m_vecItems));
  if (replaceListing)
    m_history.RemoveParentPath();
  if (!preserveTextFilter)
    SetProperty("filter", "");
  m_canFilterAdvanced = preparedFilter.enabled;
  m_filter = preparedFilter.filter;
  m_strFilterPath = std::move(preparedFilter.path);

  if (m_vecItems->GetLabel().empty())
  {
    // Removable sources
    std::vector<CMediaSource> removables;
    CServiceBroker::GetMediaManager().GetRemovableDrives(removables);
    for (const auto& s : removables)
    {
      if (URIUtils::CompareWithoutSlashAtEnd(s.strPath, m_vecItems->GetPath()))
      {
        m_vecItems->SetLabel(s.strName);
        break;
      }
    }
  }

  if (m_vecItems->GetLabel().empty())
    m_vecItems->SetLabel(CUtil::GetTitleFromPath(m_vecItems->GetPath(), true));

  // if we're getting the root source listing
  // make sure the path history is clean
  if (URIUtils::PathEquals(path, GetRootPath()))
    m_history.ClearPathHistory();

  int iWindow = GetID();
  int showLabel = 0;
  if (URIUtils::PathEquals(path, GetRootPath()))
  {
    if (iWindow == WINDOW_PICTURES)
      showLabel = 997;
    else if (iWindow == WINDOW_FILES)
      showLabel = 1026;
    else if (iWindow == WINDOW_GAMES)
      showLabel = 35250; // "Add games..."
  }
  if (m_vecItems->IsPath("sources://video/"))
    showLabel = 999;
  else if (m_vecItems->IsPath("sources://music/"))
    showLabel = 998;
  else if (m_vecItems->IsPath("sources://pictures/"))
    showLabel = 997;
  else if (m_vecItems->IsPath("sources://files/"))
    showLabel = 1026;
  else if (m_vecItems->IsPath("sources://games/"))
    showLabel = 35250; // "Add games..."
   // Add 'Add source ' item
  if (showLabel && (m_vecItems->Size() == 0 || !m_guiState->DisableAddSourceButtons()) &&
      iWindow != WINDOW_MUSIC_PLAYLIST_EDITOR)
  {
    const std::string& strLabel =
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(showLabel);
    CFileItemPtr pItem(new CFileItem(strLabel));
    pItem->SetPath("add");
    pItem->SetArt("icon", "DefaultAddSource.png");
    pItem->SetLabel(strLabel);
    pItem->SetLabelPreformatted(true);
    pItem->SetFolder(true);
    pItem->SetSpecialSort(
        CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_addSourceOnTop
            ? SortSpecial::TOP
            : SortSpecial::BOTTOM);
    m_vecItems->Add(pItem);
  }
  m_iLastControl = GetFocusedControlID();

  //  Ask the derived class if it wants to load additional info
  //  for the fileitems like media info or additional
  //  filtering on the items, setting thumbs.
  OnPrepareFileItems(*m_vecItems);
  if (!isCurrent())
    return false;

  m_vecItems->FillInDefaultIcons();

  // remember the original (untouched) list of items (for filtering etc)
  m_unfilteredItems->Assign(*m_vecItems);

  // Cache the list of items if possible
  OnCacheFileItems(*m_vecItems);
  if (!isCurrent())
    return false;

  // Consume the already successful private result, including an empty result.
  // Never re-query from the publication boundary or ignore a failed apply.
  if (!isCurrent() || m_filterGeneration != filterGeneration || g_application.IsStopping())
    return false;
  ++m_filterGeneration;
  if (!ApplyFilterItems(GetProperty("filter").asString(), preparedFilter.result.get(), nullptr) ||
      !isCurrent() || m_filterGeneration != filterGeneration + 1)
    return false;
  const uint64_t publishedFilterGeneration = m_filterGeneration;
  UpdateButtons();
  if (!isCurrent() || m_filterGeneration != publishedFilterGeneration)
    return false;

  // Restore selected item from history
  RestoreSelectedItemFromHistory();
  if (!isCurrent() || m_filterGeneration != publishedFilterGeneration)
    return false;

  m_history.AddPath(m_vecItems->GetPath(), m_strFilterPath);

  //m_history.DumpPathHistory();

  m_publishedDirectoryGeneration = requestGeneration;
  return true;
}

std::unique_ptr<XFILE::CVirtualDirectory> CGUIMediaWindow::CreateIndependentPluginRequest(
    const CURL& url)
{
  return {};
}

bool CGUIMediaWindow::QueueDirectoryPreparation(std::function<void()> work)
{
  const auto jobs = CServiceBroker::GetJobManager();
  return jobs && jobs->AddJob(new CLambdaJob(std::move(work)), nullptr, CJob::PRIORITY_DEDICATED);
}

std::unique_ptr<XFILE::CVirtualDirectory> CGUIMediaWindow::CreateForegroundDirectoryRequest()
{
  return m_rootDir.CreateRequest();
}

bool CGUIMediaWindow::WaitForForegroundDirectoryPreparation(CEvent& completed)
{
  return CGUIDialogBusy::WaitOnEvent(completed, 100, true,
                                    CGUIDialogBusy::InitialWaitPolicy::ADMIT_EXTERNAL_CALLS);
}

void CGUIMediaWindow::CancelOutstandingDirectoryPreparation()
{
  // Only the GUI owner admits and revokes requests. Workers never touch this
  // registry. Stop closes admission before cancelling the job manager.
  auto foreground = std::move(s_foregroundDirectoryRequests);
  s_foregroundDirectoryRequests.clear();
  for (const auto& weak : foreground)
  {
    if (const auto request = weak.lock())
    {
      request->Cancel();
      if (request->navigation)
        CGUIDialogBusy::EndNavigation(request->navigation->token);
    }
  }
  if (const auto refresh = s_outstandingPluginRefresh.lock())
    refresh->request->Cancel();
}

void CGUIMediaWindow::CancelForegroundDirectoryRequest(std::source_location origin)
{
  if (auto request = std::move(m_foregroundDirectoryRequest))
  {
    request->Cancel(origin);
    if (request->navigation)
    {
      CLog::Log(LOGDEBUG, "Foreground navigation {} generation {} revoked",
                request->navigation->identity, request->navigation->generation);
      EndForegroundNavigationProgress(request->navigation->token);
    }
  }
}

void CGUIMediaWindow::CancelDirectoryPreparation(std::source_location origin,
                                                  bool invalidateFilterEdit)
{
  // Revoke publication, not physical SQL execution. The single worker slot
  // remains occupied until the completion message is consumed.
  m_advancedFilterPending.reset();
  if (invalidateFilterEdit)
    m_advancedFilterEditToken.reset();
  CancelForegroundDirectoryRequest(origin);
  if (auto refresh = std::move(m_independentPluginRefresh))
  {
    CLog::Log(LOGDEBUG, "Independent plugin refresh generation {} revoked", refresh->generation);
    CLog::Log(LOGDEBUG, "OWNERSHIP retained_refresh_cancel generation={} origin={}:{}",
              refresh->generation, origin.function_name(), origin.line());
    refresh->request->Cancel();
  }
}

bool CGUIMediaWindow::HasForegroundDirectoryCapacity()
{
  std::erase_if(s_foregroundDirectoryRequests, [](const auto& weak) { return weak.expired(); });
  return std::count_if(s_foregroundDirectoryRequests.begin(), s_foregroundDirectoryRequests.end(),
                       [&](const auto& weak)
                       {
                         const auto prior = weak.lock();
                         return prior && prior->windowId == GetID() &&
                                !prior->workerRetired.load();
                       }) < 2;
}

std::unique_ptr<XFILE::CVirtualDirectory> CGUIMediaWindow::CreateForegroundNavigationRequest(
    const CURL&)
{
  return {};
}

bool CGUIMediaWindow::BeginForegroundNavigationProgress(
    const std::shared_ptr<CGUIListItem>& token, std::function<void()> cancel)
{
  return CGUIDialogBusy::BeginNavigation(token, std::move(cancel));
}

void CGUIMediaWindow::EndForegroundNavigationProgress(
    const std::shared_ptr<CGUIListItem>& token)
{
  CGUIDialogBusy::EndNavigation(token);
}

bool CGUIMediaWindow::BeginForegroundMessageUpdate(const std::string& path,
                                                    bool updateFilterPath,
                                                    bool clearCache,
                                                    bool resetHistory)
{
  // Same-path refreshes and explicit plugin-to-plugin redirects share the
  // message update contract: keep the published listing on failure, and save
  // its selection only at accepted publication. A basic label filter belongs
  // to the published listing, not to acquisition. Keep it until acceptance;
  // PublishDirectory clears it as synchronous Update historically did.
  // Advanced database filtering remains on its existing contract.
  const auto& currentPath = m_vecItems->GetPath();
  if (!URIUtils::IsPlugin(currentPath) || !URIUtils::IsPlugin(path) || m_canFilterAdvanced ||
      !m_filter.IsEmpty() || CURL(currentPath).HasOption("filter") ||
      CURL(m_strFilterPath).HasOption("filter") || CURL(path).HasOption("filter"))
    return false;
  return BeginForegroundNavigation(path, updateFilterPath, false, nullptr, nullptr,
                                   clearCache ? ForegroundRefresh::CLEAR_DISK_CACHE
                                              : ForegroundRefresh::KEEP_CACHE,
                                   resetHistory);
}

bool CGUIMediaWindow::BeginForegroundSearchResult(const std::string& path,
                                                 const CFileItem& result,
                                                 bool resetHistory)
{
  // Video database results can carry an inherited smart-playlist filter. The
  // admitted request acquires the unfiltered destination, then its private filter.
  // Plugin results retain their existing unfiltered database-context contract.
  if (!URIUtils::IsVideoDb(path) &&
      (!URIUtils::IsPlugin(path) || !m_filter.IsEmpty() ||
       CURL(m_vecItems->GetPath()).HasOption("filter") ||
       CURL(m_strFilterPath).HasOption("filter") || CURL(path).HasOption("filter")))
    return false;
  return BeginForegroundNavigation(path, true, false, nullptr, nullptr,
                                   ForegroundRefresh::NONE, resetHistory, false, &result);
}

bool CGUIMediaWindow::BeginForegroundNavigation(const std::string& path,
                                               bool updateFilterPath,
                                               bool restoreControls,
                                               const CFileItem* directory,
                                               const ParentNavigation* parent,
                                               ForegroundRefresh refresh,
                                               bool resetHistory,
                                               bool recoverRoot,
                                               const CFileItem* searchResult)
{
  auto* gui = CServiceBroker::GetGUI();
  // Only the message-refresh admission contract may bypass the legacy
  // synchronous context-menu acquisition policy, and only for its exact listing.
  const bool contextMenuAdmission = refresh != ForegroundRefresh::NONE &&
                                    m_contextMenuMessageGeneration &&
                                    *m_contextMenuMessageGeneration == m_directoryRequestGeneration;
  const bool seasonNavigation = directory && CanPrepareSeasonNavigation(path) &&
                                m_filter.IsEmpty() && !CURL(m_strFilterPath).HasOption("filter") &&
                                !CURL(m_vecItems->GetPath()).HasOption("filter");
  const bool filteredVideoNavigation = URIUtils::IsVideoDb(path) && CanContainFilter(path) &&
                                       ((directory && CURL(path).HasOption("filter")) ||
                                        (parent && CURL(parent->filterPath).HasOption("filter")));
  const bool stripFilter = CanContainFilter(path) && CURL(path).HasOption("filter");
  const auto acquisitionPath = stripFilter ? RemoveParameterFromPath(path, "filter") : path;
  if (!gui || (!m_backgroundLoad && !contextMenuAdmission) || !IsActive() ||
      (recoverRoot ? path != GetRootPath()
                   : !URIUtils::IsPlugin(path) && !(searchResult && URIUtils::IsVideoDb(path)) &&
                         !seasonNavigation && !filteredVideoNavigation) ||
      (CURL(path).HasOption("filter") && !stripFilter) || g_application.IsStopping())
    return false;
  auto& manager = gui->GetWindowManager();
  const auto window = manager.GetWindowShared(GetID());
  if (window.get() != this)
    return false;
  const auto priorGeneration = m_directoryRequestGeneration;
  const auto priorFilterGeneration = m_filterGeneration;
  const auto priorHistoryGeneration = m_history.GetGeneration();
  if (resetHistory || (recoverRoot && path.empty()))
    SetupShares(); // Snapshot configuration on the owner, not in the worker.
  auto source = CreateForegroundNavigationRequest(CURL(acquisitionPath));
  if (!source)
    return false;

  std::unique_ptr<XFILE::CVirtualDirectory> rootSource;
  if (resetHistory || recoverRoot)
  {
    if (gui != CServiceBroker::GetGUI() || g_application.IsStopping() || !IsActive() ||
        !manager.IsWindowRegistered(window) || priorGeneration != m_directoryRequestGeneration ||
        priorFilterGeneration != m_filterGeneration ||
        priorHistoryGeneration != m_history.GetGeneration())
      return true;
    if (resetHistory)
      rootSource = m_rootDir.CreateRequest();
  }
  CancelDirectoryPreparation();
  if (gui != CServiceBroker::GetGUI() || g_application.IsStopping() || !IsActive() ||
      !manager.IsWindowRegistered(window) || priorGeneration != m_directoryRequestGeneration ||
      priorFilterGeneration != m_filterGeneration || priorHistoryGeneration != m_history.GetGeneration())
    return true; // Closing a previous dialog must not supersede nested navigation.
  if (!HasForegroundDirectoryCapacity())
  {
    CLog::Log(LOGDEBUG, "Foreground navigation declined: predecessor retirement capacity");
    return true; // Do not fall back to a blocking request behind obsolete work.
  }
  auto request = std::make_shared<ForegroundDirectoryRequest>(
      std::move(source), CURL(acquisitionPath), UseFileDirectories(), true, GetID());
  request->navigation = std::make_unique<ForegroundDirectoryRequest::Navigation>();
  auto& navigation = *request->navigation;
  navigation.window = window;
  navigation.path = path;
  navigation.previousPath = m_vecItems->GetPath();
  navigation.acquisitionPath = acquisitionPath;
  navigation.recordFilteredOrigin = directory && m_canFilterAdvanced && !m_filter.IsEmpty() &&
                                    !URIUtils::PathEquals(m_strFilterPath, navigation.previousPath);
  // Monotonic diagnostic identity is distinct from the per-window generation.
  static uint64_t nextIdentity{0};
  navigation.identity = ++nextIdentity;
  navigation.generation = ++m_directoryRequestGeneration;
  navigation.filterGeneration = m_filterGeneration;
  if (refresh == ForegroundRefresh::NONE && !recoverRoot && !searchResult)
    SaveSelectedItemInHistory();
  navigation.historyGeneration = m_history.GetGeneration();
  navigation.updateFilterPath = updateFilterPath;
  navigation.restoreControls = restoreControls;
  navigation.refresh = refresh;
  navigation.recoverRoot = recoverRoot;
  if (resetHistory)
    navigation.rootRequest = std::make_unique<XFILE::CGetDirectoryItems>(
        std::move(rootSource), CURL(), UseFileDirectories(), false, true);
  if (parent)
    navigation.parent = *parent;
  if (directory)
    navigation.directory = std::make_unique<CFileItem>(*directory);
  if (searchResult)
    navigation.searchResult = std::make_unique<CFileItem>(*searchResult);

  m_foregroundDirectoryRequest = request;
  s_foregroundDirectoryRequests.emplace_back(request);
  const auto notify = [request = std::weak_ptr<ForegroundDirectoryRequest>(request),
                       manager = &manager, id = GetID()]
  {
    if (const auto cancelled = request.lock())
    {
      cancelled->Cancel();
      if (!g_application.IsStopping())
      {
        CGUIMessage ready(GUI_MSG_MEDIA_WINDOW_NAVIGATION_READY, id, 0, 0, 0,
                          cancelled->navigation->token);
        manager->SendThreadMessage(ready, id);
      }
    }
  };
  if (!BeginForegroundNavigationProgress(navigation.token, notify))
  {
    if (m_foregroundDirectoryRequest == request)
    {
      const bool revoked = request->request.WasCancelled() || g_application.IsStopping() ||
                           gui != CServiceBroker::GetGUI() || !IsActive() ||
                           !manager.IsWindowRegistered(window) ||
                           navigation.generation != m_directoryRequestGeneration ||
                           navigation.filterGeneration != m_filterGeneration ||
                           navigation.historyGeneration != m_history.GetGeneration();
      CancelForegroundDirectoryRequest();
      // An unavailable progress UI may use the old wait; a revoked request may not.
      // Closing a progress dialog can itself dispatch nested navigation.
      return revoked || gui != CServiceBroker::GetGUI() || g_application.IsStopping() ||
             !IsActive() || !manager.IsWindowRegistered(window) ||
             navigation.generation != m_directoryRequestGeneration ||
             navigation.filterGeneration != m_filterGeneration ||
             navigation.historyGeneration != m_history.GetGeneration();
    }
    return true; // Nested navigation already revoked this request.
  }
  if (m_foregroundDirectoryRequest != request || request->request.WasCancelled() ||
      !manager.IsWindowRegistered(window) || g_application.IsStopping() || !IsActive() ||
      navigation.generation != m_directoryRequestGeneration ||
      navigation.filterGeneration != m_filterGeneration ||
      navigation.historyGeneration != m_history.GetGeneration())
  {
    if (m_foregroundDirectoryRequest == request)
      CancelForegroundDirectoryRequest();
    return true;
  }
  // Invalidate the disk cache before the private worker can load it, only
  // after this exact request has obtained foreground admission.
  if (refresh == ForegroundRefresh::CLEAR_DISK_CACHE)
    RemoveDiscCache(path);
  CLog::Log(LOGDEBUG, "Foreground navigation {} generation {} admitted",
            navigation.identity, navigation.generation);
  if (searchResult)
    CLog::Log(LOGDEBUG, "OWNERSHIP directory_search_result request={} generation={} history_reset={}",
              navigation.identity, navigation.generation, resetHistory);
  if (recoverRoot)
    CLog::Log(LOGDEBUG, "OWNERSHIP directory_root_recovery request={} generation={}",
              navigation.identity, navigation.generation);
  if (refresh != ForegroundRefresh::NONE)
    CLog::Log(LOGDEBUG, "OWNERSHIP directory_message_update request={} generation={} redirect={} history_reset={}",
              navigation.identity, navigation.generation, navigation.path != navigation.previousPath,
              resetHistory);
  if (!QueueForegroundDirectoryAttempt(request))
    CancelForegroundDirectoryRequest();
  return true;
}

bool CGUIMediaWindow::QueueForegroundDirectoryAttempt(
    const std::shared_ptr<ForegroundDirectoryRequest>& request)
{
  unsigned int attempt = 0;
  if (request->navigation)
  {
    attempt = ++request->navigation->attempt;
    ++request->navigation->phaseAttempt;
  }
  auto* manager = &CServiceBroker::GetGUI()->GetWindowManager();
  const int id = GetID();
  request->completed.Reset();
  request->workerRetired.store(false);
  if (QueueDirectoryPreparation([request, manager, id, attempt]
      {
        auto* navigation = request->navigation.get();
        auto& acquisition = request->ActiveRequest();
        const auto start = std::chrono::steady_clock::now();
        try
        {
          if (!request->WasCancelled())
          {
            if (navigation && navigation->rootRequest && attempt == 1)
            {
              navigation->rootRequest->Run();
              navigation->rootItems = navigation->rootRequest->TakeResult();
              CLog::Log(LOGDEBUG, "OWNERSHIP directory_history_root request={} generation={} result={} cancelled={}",
                        navigation->identity, navigation->generation,
                        static_cast<bool>(navigation->rootItems), request->WasCancelled());
            }
            const bool rootReady = !navigation || !navigation->rootRequest || navigation->rootItems;
            if (rootReady && !request->WasCancelled() && navigation &&
                navigation->phaseAttempt == 1 && !navigation->recoverRoot)
            {
              auto cached = std::make_unique<CFileItemList>(
                  navigation->continuation ? navigation->continuationPath : navigation->acquisitionPath);
              if (cached->Load(id))
                navigation->diskItems = std::move(cached);
            }
            if (rootReady && !request->WasCancelled() &&
                (!navigation || !navigation->diskItems))
              acquisition.Run();
          }
        }
        catch (...)
        {
          CLog::Log(LOGERROR, "Foreground directory preparation failed");
        }
        if (navigation)
        {
          const auto duration = std::chrono::steady_clock::now() - start;
          navigation->slow = duration > 1s;
          CLog::Log(LOGDEBUG,
                    "Foreground navigation {} generation {} attempt {} prepared in {} us",
                    navigation->identity, navigation->generation, navigation->attempt,
                    std::chrono::duration_cast<std::chrono::microseconds>(duration).count());
        }
        if (navigation)
          CLog::Log(LOGDEBUG, "OWNERSHIP directory_attempt request={} generation={} attempt={} result={} cancelled={} disk={}",
                    navigation->identity, navigation->generation, navigation->attempt,
                    acquisition.GetResult(), request->WasCancelled(),
                    static_cast<bool>(navigation->diskItems));
        request->workerRetired.store(true);
        request->completed.Set();
        if (navigation)
        {
          CGUIMessage ready(GUI_MSG_MEDIA_WINDOW_NAVIGATION_READY, id, 0, attempt, 0, navigation->token);
          manager->SendThreadMessage(ready, id);
        }
      }))
    return true;
  request->workerRetired.store(true);
  return false;
}

void CGUIMediaWindow::CompleteForegroundNavigation(const CGUIMessage& message)
{
  auto request = m_foregroundDirectoryRequest;
  if (!request || !request->navigation || message.GetItem() != request->navigation->token)
    return;
  auto& navigation = *request->navigation;
  auto* gui = CServiceBroker::GetGUI();
  const auto window = navigation.window.lock();
  DirectoryUpdate update{navigation.path, navigation.previousPath, window,
                         navigation.generation, navigation.filterGeneration,
                         navigation.historyGeneration};
  const auto current = [&]
  {
    return gui && gui == CServiceBroker::GetGUI() && !g_application.IsStopping() && IsActive() &&
           window.get() == this && IsCurrentDirectoryUpdate(update) &&
           update.filterGeneration == m_filterGeneration &&
           update.historyGeneration == m_history.GetGeneration() &&
           update.previousPath == m_vecItems->GetPath() && !request->WasCancelled();
  };
  CGUIWindow::ScopedDispatch dispatch(*this);
  if (!current())
  {
    if (m_foregroundDirectoryRequest == request)
      CancelForegroundDirectoryRequest();
    return;
  }
  if (!request->workerRetired.load() ||
      static_cast<unsigned int>(message.GetParam1()) != navigation.attempt)
    return; // Only a retired attempt may transfer a result or process requirements.

  if (navigation.publication)
  {
    if (!navigation.publication->filterSuccess)
    {
      CLog::Log(LOGDEBUG, "OWNERSHIP inherited_directory_filter rejected generation={}",
                navigation.generation);
      CancelForegroundDirectoryRequest();
      return;
    }
    PublishForegroundNavigation(request);
    return;
  }

  // Preserve foreground interactive requirements and at most one retry, using
  // the same private backend, not a fresh directory request.
  if (!navigation.recoverRoot && (!navigation.rootRequest || navigation.rootItems) &&
      !navigation.diskItems && !request->ActiveRequest().GetResult() && navigation.phaseAttempt == 1)
  {
    const auto impl = request->ActiveRequest().GetDirImpl();
    const bool retry = !impl || impl->ProcessRequirements();
    if (m_foregroundDirectoryRequest != request || !current())
    {
      if (m_foregroundDirectoryRequest == request)
        CancelForegroundDirectoryRequest();
      return;
    }
    if (retry && QueueForegroundDirectoryAttempt(request))
      return;
  }

  std::unique_ptr<XFILE::CDirectoryCache::PendingWrite> cacheWrite;
  auto items = navigation.diskItems ? std::move(navigation.diskItems)
                                     : request->ActiveRequest().TakeResult(&cacheWrite);
  if (items)
  {
    const auto continuation = GetDirectoryContinuation(*items);
    if (m_foregroundDirectoryRequest != request || !current())
    {
      if (m_foregroundDirectoryRequest == request)
        CancelForegroundDirectoryRequest();
      return;
    }
    if (continuation)
    {
      // A season continuation stays under the original admission, progress
      // token and generations. Never publish the intermediate listing/cache.
      if (navigation.continuation || continuation->empty() ||
          *continuation == navigation.acquisitionPath)
      {
        CancelForegroundDirectoryRequest();
        return;
      }
      auto source = CreateForegroundNavigationRequest(CURL(*continuation));
      if (m_foregroundDirectoryRequest != request || !current() || !source)
      {
        if (m_foregroundDirectoryRequest == request)
          CancelForegroundDirectoryRequest();
        return;
      }
      navigation.continuationPath = *continuation;
      navigation.continuation = std::make_unique<XFILE::CGetDirectoryItems>(
          std::move(source), CURL(*continuation), UseFileDirectories(), true, true);
      navigation.phaseAttempt = 0;
      CLog::Log(LOGDEBUG, "OWNERSHIP directory_continuation request={} generation={}",
                navigation.identity, navigation.generation);
      if (!QueueForegroundDirectoryAttempt(request))
        CancelForegroundDirectoryRequest();
      return;
    }
  }

  const auto endRequest = [&]
  {
    if (m_foregroundDirectoryRequest == request)
    {
      m_foregroundDirectoryRequest.reset();
      EndForegroundNavigationProgress(navigation.token);
    }
  };
  // The original OnClick guard has unwound. Keep the same publication-time
  // reentrancy protection without clearing an enclosing owner's guard.
  std::optional<CUpdateGuard> updateGuard;
  if (!m_vecItemsUpdating)
    updateGuard.emplace(m_vecItemsUpdating);
  // A failed independently prepared directory must not re-enter synchronous
  // Update or consume history. Keep an existing publication; cold activation
  // may instead admit one private root recovery. Its failure is terminal.
  const auto recover = [&]
  {
    if (!current())
      return;
    if (navigation.recoverRoot || navigation.searchResult || m_publishedDirectoryGeneration ||
        URIUtils::PathEquals(update.path, GetRootPath()))
    {
      CLog::Log(LOGDEBUG, "OWNERSHIP directory_failure request={} generation={} recovery_root={} retained={}",
                navigation.identity, navigation.generation, navigation.recoverRoot,
                m_publishedDirectoryGeneration.has_value());
      return;
    }
    CLog::Log(LOGDEBUG, "OWNERSHIP directory_failure request={} generation={} recovery_root=false retained=false",
              navigation.identity, navigation.generation);
    // Admission can refuse or be superseded; neither case authorizes a
    // synchronous fallback. The recovery gets its own identity and generation.
    BeginForegroundNavigation(GetRootPath(), true, navigation.restoreControls, nullptr, nullptr,
                              ForegroundRefresh::NONE, false, true);
  };
  if (!items)
  {
    endRequest();
    if (!current())
      return;
    if (navigation.parent)
    {
      CLog::Log(LOGWARNING, "Foreground parent navigation {} failed; retaining current listing",
                navigation.identity);
      return;
    }
    if (navigation.refresh != ForegroundRefresh::NONE)
    {
      CLog::Log(LOGWARNING, "Foreground refresh {} failed; retaining current listing",
                navigation.identity);
      return;
    }
    recover();
    if (navigation.directory && current() && gui == CServiceBroker::GetGUI() &&
        gui->GetWindowManager().IsWindowRegistered(window) && IsActive() &&
        !g_application.IsStopping() && !m_foregroundDirectoryRequest)
      ShowShareErrorMessage(navigation.directory.get());
    return;
  }

  const auto stillCurrent = [&]
  {
    if (m_foregroundDirectoryRequest != request)
      return false;
    if (current())
      return true;
    CancelForegroundDirectoryRequest();
    return false;
  };
  const auto start = std::chrono::steady_clock::now();
  if (!stillCurrent())
    return;
  auto publication = std::make_unique<ForegroundDirectoryRequest::PreparedPublication>();
  if (cacheWrite && navigation.slow && items->CacheToDiscIfSlow())
  {
    publication->diskWrite = std::make_unique<CFileItemList>();
    publication->diskWrite->Copy(*items);
  }
  publication->cacheWrite = std::move(cacheWrite);
  auto& prepared = publication->items;
  prepared.Assign(*items);
  if (!stillCurrent())
    return;
  const auto* parent = navigation.parent ? &*navigation.parent : nullptr;
  std::string resetParentPath;
  if (navigation.rootRequest)
  {
    if (!navigation.rootItems)
    {
      endRequest();
      return;
    }
    publication->history.emplace(m_history);
    BuildHistoryForPath(*publication->history, update.path, navigation.rootItems.get());
    resetParentPath = publication->history->GetParentPath(update.path);
  }
  else if (navigation.recordFilteredOrigin)
  {
    // Record the filtered origin privately; failed/cancelled navigation must
    // not replace the live path history just to prepare a destination.
    publication->history.emplace(m_history);
    publication->history->RemoveParentPath();
    publication->history->AddPath(navigation.previousPath, m_strFilterPath);
    resetParentPath = publication->history->GetParentPath(navigation.acquisitionPath);
  }
  const auto* parentItemPath = parent ? &parent->parentItemPath
                                     : publication->history ? &resetParentPath : nullptr;
  const auto& finalPath = navigation.continuation ? navigation.continuationPath
                                                  : navigation.acquisitionPath;
  if (!FinalizeRetrievedDirectory(finalPath, prepared, parentItemPath))
  {
    endRequest();
    if (current())
    {
      if (parent)
        CLog::Log(LOGWARNING, "Foreground parent navigation {} finalization failed",
                  navigation.identity);
      else if (navigation.refresh != ForegroundRefresh::NONE)
        CLog::Log(LOGWARNING, "Foreground refresh {} finalization failed",
                  navigation.identity);
      else
        recover();
    }
    return;
  }
  if (!stillCurrent())
    return;
  if (!ResolveDirectoryFilter(update.path, prepared, navigation.updateFilterPath, parent,
                              publication->filter))
  {
    endRequest();
    return;
  }
  if (!stillCurrent())
    return;
  publication->finalizeDuration = std::chrono::steady_clock::now() - start;
  const bool needsQuery = NeedsDirectoryFilterQuery(publication->filter);
  publication->filterSuccess = !needsQuery;
  if (needsQuery)
  {
    // Snapshot the query on the owner. The worker retains only the exact
    // request, its private state and its value-owned query callable.
    AdvancedFilterQuery query;
    try
    {
      query = CreateAdvancedFilterQuery();
    }
    catch (...)
    {
      CLog::Log(LOGERROR, "Inherited directory filter query factory failed");
    }
    if (!stillCurrent())
      return;
    navigation.publication = std::move(publication);
    if (!query || !QueueForegroundFilterPreparation(request, std::move(query)))
    {
      if (m_foregroundDirectoryRequest == request)
        CancelForegroundDirectoryRequest();
    }
    return;
  }
  navigation.publication = std::move(publication);
  updateGuard.reset();
  PublishForegroundNavigation(request);
}

bool CGUIMediaWindow::QueueForegroundFilterPreparation(
    const std::shared_ptr<ForegroundDirectoryRequest>& request, AdvancedFilterQuery query)
{
  auto& navigation = *request->navigation;
  const auto attempt = ++navigation.attempt;
  auto* manager = &CServiceBroker::GetGUI()->GetWindowManager();
  const int id = GetID();
  const auto token = navigation.token;
  request->completed.Reset();
  request->workerRetired.store(false);
  if (QueueDirectoryPreparation([request, query = std::move(query), manager, id, attempt, token]
      {
        auto& candidate = *request->navigation->publication;
        if (!request->WasCancelled())
          candidate.filterSuccess = QueryDirectoryFilter(candidate.filter, query);
        CLog::Log(LOGDEBUG,
                  "OWNERSHIP inherited_directory_filter prepared generation={} result={} cancelled={}",
                  request->navigation->generation, candidate.filterSuccess, request->WasCancelled());
        request->workerRetired.store(true);
        request->completed.Set();
        CGUIMessage ready(GUI_MSG_MEDIA_WINDOW_NAVIGATION_READY, id, 0, attempt, 0, token);
        manager->SendThreadMessage(ready, id);
      }))
    return true;
  request->workerRetired.store(true);
  return false;
}

void CGUIMediaWindow::PublishForegroundNavigation(
    const std::shared_ptr<ForegroundDirectoryRequest>& request)
{
  auto& navigation = *request->navigation;
  auto* gui = CServiceBroker::GetGUI();
  const auto window = navigation.window.lock();
  DirectoryUpdate update{navigation.path, navigation.previousPath, window,
                         navigation.generation, navigation.filterGeneration,
                         navigation.historyGeneration};
  const auto current = [&]
  {
    return gui && gui == CServiceBroker::GetGUI() && !g_application.IsStopping() && IsActive() &&
           window.get() == this && IsCurrentDirectoryUpdate(update) &&
           update.filterGeneration == m_filterGeneration &&
           update.historyGeneration == m_history.GetGeneration() &&
           update.previousPath == m_vecItems->GetPath() && !request->WasCancelled();
  };
  if (m_foregroundDirectoryRequest != request)
    return;
  if (!current())
  {
    CancelForegroundDirectoryRequest();
    return;
  }
  if (!request->workerRetired.load() || !navigation.publication ||
      !navigation.publication->filterSuccess)
    return;
  auto publication = std::move(navigation.publication);
  // Detach only after every private preparation completed. Closing the busy
  // dialog can dispatch nested work; revalidate all authority afterwards.
  m_foregroundDirectoryRequest.reset();
  EndForegroundNavigationProgress(navigation.token);
  if (!current())
    return;
  std::optional<CUpdateGuard> updateGuard;
  if (!m_vecItemsUpdating)
    updateGuard.emplace(m_vecItemsUpdating);
  // Keep the published listing and its thumbnail loader active until every
  // private query has succeeded. Only accepted publication interrupts loading.
  BeforeIndependentDirectoryPublication();
  if (!current())
    return;
  const auto* parent = navigation.parent ? &*navigation.parent : nullptr;
  if (navigation.refresh != ForegroundRefresh::NONE || navigation.searchResult)
  {
    if (publication->history)
      SaveSelectedItemInHistory(*publication->history);
    else
    {
      SaveSelectedItemInHistory();
      update.historyGeneration = m_history.GetGeneration();
    }
  }
  const auto publicationStart = std::chrono::steady_clock::now();
  if (!PublishDirectory(update, publication->items, navigation.updateFilterPath, parent,
                        publication->history ? &*publication->history : nullptr, false,
                        &publication->filter) ||
      !IsCurrentDirectoryUpdate(update) || !IsActive() || g_application.IsStopping())
    return;
  if (publication->cacheWrite && g_directoryCache.PublishWrite(*publication->cacheWrite) &&
      publication->diskWrite)
    publication->diskWrite->Save(GetID());
  const auto publishedHistoryGeneration = m_history.GetGeneration();
  const auto publishedFilterGeneration = m_filterGeneration;
  AfterIndependentDirectoryPublication();
  if (IsCurrentDirectoryUpdate(update) && IsActive() && !g_application.IsStopping())
  {
    SetInitialVisibility();
    if (navigation.restoreControls)
      RestoreControlStates();
    SetInitialVisibility();
    if (navigation.searchResult && IsCurrentDirectoryUpdate(update) && IsActive() &&
        !g_application.IsStopping() && publishedHistoryGeneration == m_history.GetGeneration() &&
        publishedFilterGeneration == m_filterGeneration)
    {
      // The flattened-library setting historically clears path history after
      // Update. Other search results publish the privately rebuilt history.
      if (!navigation.rootRequest)
        m_history.ClearPathHistory();
      SelectPublishedSearchResult(*navigation.searchResult);
    }
    CLog::Log(LOGDEBUG,
              "Foreground navigation {} generation {} published: finalize {} us, publication {} us",
              navigation.identity, navigation.generation,
              std::chrono::duration_cast<std::chrono::microseconds>(publication->finalizeDuration).count(),
              std::chrono::duration_cast<std::chrono::microseconds>(
                  std::chrono::steady_clock::now() - publicationStart).count());
  }

  // Preserve the original empty-parent traversal rule. Each plugin parent is
  // a separately admitted operation; no waiting for its worker on the GUI stack.
  if (parent && IsCurrentDirectoryUpdate(update) && IsActive() && !g_application.IsStopping() &&
      publishedHistoryGeneration == m_history.GetGeneration() &&
      publishedFilterGeneration == m_filterGeneration && !m_vecItems->GetPath().empty() &&
      (m_filter.IsEmpty() ? m_vecItems->Size() : m_unfilteredItems->Size()) <= 0)
  {
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Info,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(2080),
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(2081));
    updateGuard.reset();
    GoParentFolder();
  }
}

bool CGUIMediaWindow::BeginIndependentPluginRefresh(const std::string& path)
{
  if (!m_publishedDirectoryGeneration ||
      *m_publishedDirectoryGeneration != m_directoryRequestGeneration ||
      !URIUtils::IsPlugin(path) || m_canFilterAdvanced || !m_filter.IsEmpty() ||
      CURL(m_strFilterPath).HasOption("filter") || CURL(path).HasOption("filter"))
    return false;

  // Do not fall back to blocking owner execution when the single slot is busy.
  // A newer activation may retain its existing listing until another refresh.
  if (!s_outstandingPluginRefresh.expired())
    return true;

  // The factory is an explicit opt-in by the production video window. Other
  // window implementations keep the existing virtual retrieval contract.
  auto request = CreateIndependentPluginRequest(CURL(path));
  if (!request)
    return false;

  auto refresh = std::make_shared<IndependentPluginRefresh>();
  refresh->path = path;
  refresh->generation = m_directoryRequestGeneration;
  refresh->filterGeneration = m_filterGeneration;
  refresh->historyGeneration = m_history.GetGeneration();
  refresh->request = std::make_unique<XFILE::CGetDirectoryItems>(
      std::move(request), CURL(path), UseFileDirectories(), true, true);

  auto* manager = &CServiceBroker::GetGUI()->GetWindowManager();
  const int id = GetID();
  m_independentPluginRefresh = refresh;
  s_outstandingPluginRefresh = refresh;
  CLog::Log(LOGDEBUG, "Independent plugin refresh generation {} admitted", refresh->generation);
  if (!QueueDirectoryPreparation([refresh, manager, id]
      {
        try
        {
          if (!refresh->request->WasCancelled())
          {
            auto cached = std::make_unique<CFileItemList>(refresh->path);
            if (cached->Load(id))
              refresh->diskItems = std::move(cached);
            else
            {
              const auto start = std::chrono::steady_clock::now();
              refresh->request->Run();
              refresh->slow = std::chrono::steady_clock::now() - start > 1s;
            }
          }
        }
        catch (...)
        {
          // No successful result is available after an exceptional acquisition.
          CLog::Log(LOGERROR, "Independent plugin refresh preparation failed");
        }
        // Queue publication is the handoff for the private result fields.
        // No pointer to a window is retained or dereferenced on this worker.
        CLog::Log(LOGDEBUG, "Independent plugin refresh generation {} preparation completed",
                  refresh->generation);
        CGUIMessage ready(GUI_MSG_MEDIA_WINDOW_REFRESH_READY, id, 0, 0, 0, refresh->token);
        manager->SendThreadMessage(ready, id);
      }))
  {
    CancelDirectoryPreparation();
  }
  return true;
}

void CGUIMediaWindow::CompleteIndependentPluginRefresh(const CGUIMessage& message)
{
  if (!m_independentPluginRefresh || message.GetItem() != m_independentPluginRefresh->token)
    return;

  auto refresh = std::move(m_independentPluginRefresh);
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || g_application.IsStopping() || refresh->request->WasCancelled() || !IsActive())
    return;
  auto& manager = gui->GetWindowManager();
  const auto window = manager.GetWindowShared(GetID());
  if (window.get() != this || refresh->generation != m_directoryRequestGeneration ||
      refresh->filterGeneration != m_filterGeneration ||
      refresh->historyGeneration != m_history.GetGeneration() ||
      refresh->path != m_vecItems->GetPath())
    return;

  std::unique_ptr<XFILE::CDirectoryCache::PendingWrite> cacheWrite;
  auto items = refresh->diskItems ? std::move(refresh->diskItems)
                                  : refresh->request->TakeResult(&cacheWrite);
  // A refresh failure must not navigate away from the retained listing.
  if (!items)
  {
    CLog::Log(LOGDEBUG, "Independent plugin refresh generation {} produced no listing",
              refresh->generation);
    return;
  }

  CGUIWindow::ScopedDispatch dispatch(*this);
  BeforeIndependentDirectoryPublication();
  if (g_application.IsStopping() || !manager.IsWindowRegistered(window) || !IsActive() ||
      refresh->generation != m_directoryRequestGeneration ||
      refresh->filterGeneration != m_filterGeneration ||
      refresh->historyGeneration != m_history.GetGeneration() ||
      refresh->path != m_vecItems->GetPath())
    return;

  // Save the selection at acceptance, not at admission: the user was free to
  // move the selection while the worker prepared the replacement.
  SaveSelectedItemInHistory();
  const DirectoryUpdate update{refresh->path, refresh->path, window,
                               ++m_directoryRequestGeneration, m_filterGeneration,
                               m_history.GetGeneration()};
  const auto current = [&]
  {
    return !g_application.IsStopping() && IsActive() && IsCurrentDirectoryUpdate(update) &&
           update.filterGeneration == m_filterGeneration &&
           update.historyGeneration == m_history.GetGeneration();
  };
  // Keep a raw disk-cache candidate only when the existing slow-cache policy
  // needs it. The memory-cache candidate already owns a separate deep copy.
  std::unique_ptr<CFileItemList> diskWrite;
  if (cacheWrite && refresh->slow && items->CacheToDiscIfSlow())
  {
    diskWrite = std::make_unique<CFileItemList>();
    diskWrite->Copy(*items);
  }
  CFileItemList prepared;
  prepared.Assign(*items);
  if (!current() || !FinalizeRetrievedDirectory(update.path, prepared) || !current())
    return;
  // A playback return refresh is a replacement of the same listing, not a
  // new navigation. Apply the still-current text filter to the new items.
  if (PublishDirectory(update, prepared, false, nullptr, nullptr, true) &&
      IsCurrentDirectoryUpdate(update) && IsActive())
  {
    // A rejected cache revision must not be republished on disk. Only a
    // successfully published, still-current listing may accept either write.
    if (cacheWrite && g_directoryCache.PublishWrite(*cacheWrite) && diskWrite)
      diskWrite->Save(GetID());
    CLog::Log(LOGDEBUG, "Independent plugin refresh generation {} published", refresh->generation);
    AfterIndependentDirectoryPublication();
    SetInitialVisibility();
  }
}

bool CGUIMediaWindow::Refresh(bool clearCache /* = false */)
{
  std::string strCurrentDirectory = m_vecItems->GetPath();
  if (strCurrentDirectory == "?")
    return false;

  if (clearCache)
    RemoveDiscCache(strCurrentDirectory);

  bool ret = true;

  // get the original number of items
  if (!Update(strCurrentDirectory, false))
  {
    ret = false;
  }

  return ret;
}

/*!
 * \brief On prepare file items
 *
 * This function will be called by Update() before the labels of the fileitems
 * are formatted.
 *
 * \note Override this function to set custom thumbs or load additional media
 * info.
 *
 * It's used to load tag info for music.
 */
void CGUIMediaWindow::OnPrepareFileItems(CFileItemList &items)
{
  CFileItemListModification::GetInstance().Modify(items);
}

/*!
 * \brief On cache file items
 *
 * This function will be called by Update() before
 * any additional formatting, filtering or sorting is applied.
 *
 * \note Override this function to define a custom caching behaviour.
 */
void CGUIMediaWindow::OnCacheFileItems(CFileItemList &items)
{
  // Should these items be saved to the hdd
  if (items.CacheToDiscAlways() && !IsFiltered())
    items.Save(GetID());
}

/*!
 * \brief On click
 *
 * With this function you can react on a users click in the list/thumb panel.
 * It returns true, if the click is handled.
 * This function calls OnPlayMedia()
 */
bool CGUIMediaWindow::OnClick(int iItem, const std::string &player)
{
  if (iItem < 0 || iItem >= m_vecItems->Size())
    return true;

  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  CFileItemPtr pItem = m_vecItems->Get(iItem);

  if (pItem->IsParentFolder())
  {
    GoParentFolder();
    return true;
  }

  if (pItem->GetPath() == "add" || pItem->GetPath() == "sources://add/") // 'add source button' in empty root
  {
    if (profileManager->IsMasterProfile())
    {
      if (!g_passwordManager.IsMasterLockUnlocked(true))
        return false;
    }
    else if (!profileManager->GetCurrentProfile().canWriteSources() && !g_passwordManager.IsProfileLockUnlocked())
      return false;

    if (OnAddMediaSource())
      Refresh(true);

    return true;
  }

  if (!pItem->IsFolder() && pItem->IsFileFolder(FileFolderType::MASK_ONCLICK))
  {
    XFILE::IFileDirectory *pFileDirectory = nullptr;
    pFileDirectory = XFILE::CFileDirectoryFactory::Create(pItem->GetURL(), pItem.get(), "");
    if(pFileDirectory)
      pItem->SetFolder(true);
    else if (pItem->IsFolder())
      pItem->SetFolder(false);
    delete pFileDirectory;
  }

  if (pItem->IsScript())
  {
    // execute the script
    CURL url(pItem->GetPath());
    AddonPtr addon;
    if (CServiceBroker::GetAddonMgr().GetAddon(url.GetHostName(), addon, AddonType::SCRIPT,
                                               OnlyEnabled::CHOICE_YES))
    {
      if (!CScriptInvocationManager::GetInstance().Stop(addon->LibPath()))
      {
        CServiceBroker::GetAddonMgr().UpdateLastUsed(addon->ID());
        CScriptInvocationManager::GetInstance().ExecuteAsync(addon->LibPath(), addon);
      }
      return true;
    }
  }

  if (pItem->IsFolder())
  {
    if (pItem->IsShareOrDrive())
    {
      const std::string& strLockType=m_guiState->GetLockType();
      if (profileManager->GetMasterProfile().getLockMode() != LockMode::EVERYONE)
        if (!strLockType.empty() && !g_passwordManager.IsItemUnlocked(pItem.get(), strLockType))
            return true;

      if (!HaveDiscOrConnection(pItem->GetPath(), pItem->GetDriveType()))
        return true;
    }

    // check for the partymode playlist items - they may not exist yet
    if ((pItem->GetPath() == profileManager->GetUserDataItem("PartyMode.xsp")) ||
        (pItem->GetPath() == profileManager->GetUserDataItem("PartyMode-Video.xsp")))
    {
      // party mode playlist item - if it doesn't exist, prompt for user to define it
      if (!CFileUtils::Exists(pItem->GetPath()))
      {
        m_vecItems->RemoveDiscCache(GetID());
        if (CGUIDialogSmartPlaylistEditor::EditPlaylist(pItem->GetPath()))
          Refresh();
        return true;
      }
    }

    // remove the directory cache if the folder is not normally cached
    CFileItemList items(pItem->GetPath());
    if (!items.AlwaysCache())
      items.RemoveDiscCache(GetID());

    if (m_vecItemsUpdating)
    {
      CLog::Log(LOGWARNING, "CGUIMediaWindow::OnClick - updating in progress");
      return true;
    }
    CUpdateGuard ug(m_vecItemsUpdating);

    CFileItem directory(*pItem);
    if (BeginForegroundNavigation(directory.GetPath(), true, false, &directory))
      return true;
    // if we have a filtered list, we need to add the filtered
    // path to be able to come back to the filtered view
    std::string strCurrentDirectory = m_vecItems->GetPath();
    if (m_canFilterAdvanced && !m_filter.IsEmpty() &&
        !URIUtils::PathEquals(m_strFilterPath, strCurrentDirectory))
    {
      m_history.RemoveParentPath();
      m_history.AddPath(strCurrentDirectory, m_strFilterPath);
    }

    if (!Update(directory.GetPath()))
      ShowShareErrorMessage(&directory);

    return true;
  }
  else if (pItem->IsPlugin() && !pItem->GetProperty("isplayable").asBoolean())
  {
    bool resume = pItem->GetStartOffset() == STARTOFFSET_RESUME;
    return XFILE::CPluginDirectory::RunScriptWithParams(pItem->GetURL(), resume);
  }
#if defined(TARGET_ANDROID)
  else if (pItem->IsAndroidApp())
  {
    std::string appName = URIUtils::GetFileName(pItem->GetPath());
    CLog::Log(LOGDEBUG, "CGUIMediaWindow::OnClick Trying to run: {}", appName);
    return CXBMCApp::StartActivity(appName);
  }
#endif
  else
  {
    SaveSelectedItemInHistory();

    if (pItem->GetPath() == "newplaylist://")
    {
      m_vecItems->RemoveDiscCache(GetID());
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_MUSIC_PLAYLIST_EDITOR,"newplaylist://");
      return true;
    }
    else if (StringUtils::StartsWithNoCase(pItem->GetPath(), "newsmartplaylist://"))
    {
      m_vecItems->RemoveDiscCache(GetID());
      if (CGUIDialogSmartPlaylistEditor::NewPlaylist(pItem->GetPath().substr(19)))
        Refresh();
      return true;
    }

    bool autoplay = m_guiState.get() && m_guiState->AutoPlayNextItem();

    if (m_vecItems->IsPlugin())
    {
      CURL url(m_vecItems->GetPath());
      AddonPtr addon;
      if (CServiceBroker::GetAddonMgr().GetAddon(url.GetHostName(), addon, OnlyEnabled::CHOICE_YES))
      {
        const auto plugin = std::dynamic_pointer_cast<CPluginSource>(addon);
        if (plugin && plugin->Provides(CPluginSource::Content::AUDIO))
        {
          CFileItemList items;
          std::unique_ptr<CGUIViewState> state(CGUIViewState::GetViewState(GetID(), items));
          autoplay = state.get() && state->AutoPlayNextItem();
        }
      }
    }

    if (autoplay && !g_partyModeManager.IsEnabled())
    {
      return OnPlayAndQueueMedia(pItem, player);
    }
    else
    {
      return OnPlayMedia(iItem, player);
    }
  }

  return false;
}

bool CGUIMediaWindow::OnSelect(int item)
{
  return OnClick(item);
}

/*!
 * \brief Check disc or connection present
 *
 * Checks if there is a disc in the dvd drive and whether the
 * network is connected or not.
 */
bool CGUIMediaWindow::HaveDiscOrConnection(const std::string& strPath, SourceType iDriveType)
{
  if (iDriveType == SourceType::OPTICAL_DISC)
  {
    if (!CServiceBroker::GetMediaManager().IsDiscInDrive(strPath))
    {
      HELPERS::ShowOKDialogText(CVariant{218}, CVariant{219});
      return false;
    }
  }
  else if (iDriveType == SourceType::REMOTE)
  {
    //! @todo Handle not connected to a remote share
    if (!CServiceBroker::GetNetwork().IsConnected())
    {
      HELPERS::ShowOKDialogText(CVariant{220}, CVariant{221});
      return false;
    }
  }

  return true;
}

/*!
 * \brief Shows a standard error message for a given pItem.
 */
void CGUIMediaWindow::ShowShareErrorMessage(CFileItem* pItem) const
{
  if (!pItem->IsShareOrDrive())
    return;

  int idMessageText = 0;
  CURL url(pItem->GetPath());

  if (url.IsProtocol("smb") && url.GetHostName().empty()) //  smb workgroup
    idMessageText = 15303; // Workgroup not found
  else if (pItem->GetDriveType() == SourceType::REMOTE || URIUtils::IsRemote(pItem->GetPath()))
    idMessageText = 15301; // Could not connect to network server
  else
    idMessageText = 15300; // Path not found or invalid

  HELPERS::ShowOKDialogText(CVariant{220}, CVariant{idMessageText});
}

/*!
 * \brief Go one directory up on list items
 *
 * The function goes up one level in the directory tree
 */
bool CGUIMediaWindow::GoParentFolder()
{
  // Empty listings can require walking many history entries. Keep the traversal
  // iterative so each parent does not consume another GUI-thread stack frame.
  while (true)
  {
    if (m_vecItems->IsVirtualDirectoryRoot())
      return false;

    if (URIUtils::PathEquals(m_vecItems->GetPath(), GetRootPath()))
      return false;

    //m_history.DumpPathHistory();

    const std::string currentPath = m_vecItems->GetPath();
    std::size_t skip = 0;
    std::string parentPath = m_history.GetParentPathAfter(skip);
    // Check if a) the current folder is on the stack more than once, (parent is
    // often same as current), OR
    // b) the parent is an xml file (happens when ActivateWindow() called with
    // a node file) and so current path is the result of expanding the xml.
    // Keep going until there's nothing left or they dont match anymore.
    while (!parentPath.empty() &&
           (URIUtils::PathEquals(parentPath, currentPath, true) ||
            StringUtils::EndsWith(parentPath, ".xml/") || StringUtils::EndsWith(parentPath, ".xml")))
    {
      parentPath = m_history.GetParentPathAfter(++skip);
    }

    // remove the current filter but only if the parent
    // item doesn't have a filter as well
    CURL filterUrl(m_strFilterPath);
    if (filterUrl.HasOption("filter"))
    {
      CURL parentUrl(m_history.GetParentPathAfter(skip, "", true));
      if (!parentUrl.HasOption("filter"))
      {
        // Preserve the synchronous filter-removal contract.
        for (std::size_t i = 0; i < skip; ++i)
          m_history.RemoveParentPath();
        // we need to overwrite m_strFilterPath because
        // Refresh() will set updateFilterPath to false
        m_strFilterPath.clear();
        Refresh();
        return true;
      }
    }

    // Project history and the filter context before admitting a plugin parent.
    // Duplicate/current/XML entries and the target are consumed together only
    // when the owner accepts the listing. A filtered video database parent
    // can prepare its inherited query under the same projected history.
    const ParentNavigation parent{skip + 1, m_history.GetParentPathAfter(skip, "", true),
                                  m_history.GetParentPathAfter(skip + 1, parentPath)};
    const bool unfiltered = !filterUrl.HasOption("filter") &&
                            !CURL(parent.filterPath).HasOption("filter");
    const bool filteredVideoParent = URIUtils::IsVideoDb(parentPath) &&
                                     CanContainFilter(parentPath) &&
                                     CURL(parent.filterPath).HasOption("filter");
    if ((unfiltered || filteredVideoParent) &&
        BeginForegroundNavigation(parentPath, false, false, nullptr, &parent))
      return true;

    m_strFilterPath = parent.filterPath;
    for (std::size_t i = 0; i < parent.historyPops; ++i)
      m_history.RemoveParentPath();

    if (!Update(parentPath, false))
      return false;

    // No items to show so go another level up without recursing
    if (!m_vecItems->GetPath().empty() &&
        (m_filter.IsEmpty() ? m_vecItems->Size() : m_unfilteredItems->Size()) <= 0)
    {
      CGUIDialogKaiToast::QueueNotification(
          CGUIDialogKaiToast::Info,
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(2080),
          CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(2081));
      continue;
    }
    return true;
  }
}

void CGUIMediaWindow::SaveSelectedItemInHistory()
{
  SaveSelectedItemInHistory(m_history);
}

void CGUIMediaWindow::SaveSelectedItemInHistory(CDirectoryHistory& history)
{
  int iItem = m_viewControl.GetSelectedItem();
  std::string strSelectedItem;
  if (iItem >= 0 && iItem < m_vecItems->Size())
  {
    CFileItemPtr pItem = m_vecItems->Get(iItem);
    GetDirectoryHistoryString(pItem.get(), strSelectedItem);
  }

  history.SetSelectedItem(strSelectedItem, m_vecItems->GetPath(), iItem);
}

void CGUIMediaWindow::RestoreSelectedItemFromHistory()
{
  std::string strSelectedItem = m_history.GetSelectedItem(m_vecItems->GetPath());

  if (!strSelectedItem.empty())
  {
    for (int i = 0; i < m_vecItems->Size(); ++i)
    {
      CFileItemPtr pItem = m_vecItems->Get(i);
      std::string strHistory;
      GetDirectoryHistoryString(pItem.get(), strHistory);
      // set selected item if equals with history
      if (strHistory == strSelectedItem)
      {
        m_viewControl.SetSelectedItem(i);
        return;
      }
    }
  }

  // Exact item not found - maybe deleted, watched status change, filtered out, ...
  // Attempt to restore the position of the selection
  int selectedItemIndex = m_history.GetSelectedItemIndex(m_vecItems->GetPath());
  if (selectedItemIndex >= 0 && m_vecItems->Size() > 0)
  {
    int newIndex = std::min(selectedItemIndex, m_vecItems->Size() - 1);
    m_viewControl.SetSelectedItem(newIndex);
    return;
  }

  // Fallback: select the first item
  m_viewControl.SetSelectedItem(0);
}

/*!
 * \brief Get history string for given file item
 *
 * \note Override the function to change the default behavior on how
 * a selected item history should look like
 */
void CGUIMediaWindow::GetDirectoryHistoryString(const CFileItem* pItem, std::string& strHistoryString) const
{
  if (pItem->IsShareOrDrive())
  {
    // We are in the virtual directory

    // History string of the DVD drive
    // must be handled separately
    if (pItem->GetDriveType() == SourceType::OPTICAL_DISC)
    {
      // Remove disc label from item label
      // and use as history string, m_strPath
      // can change for new discs
      std::string strLabel = pItem->GetLabel();
      size_t nPosOpen = strLabel.find('(');
      size_t nPosClose = strLabel.rfind(')');
      if (nPosOpen != std::string::npos &&
          nPosClose != std::string::npos &&
          nPosClose > nPosOpen)
      {
        strLabel.erase(nPosOpen + 1, (nPosClose) - (nPosOpen + 1));
        strHistoryString = strLabel;
      }
      else
        strHistoryString = strLabel;
    }
    else
    {
      // Other items in virtual directory
      std::string strPath = pItem->GetPath();
      URIUtils::RemoveSlashAtEnd(strPath);

      strHistoryString = pItem->GetLabel() + strPath;
    }
  }
  else if (pItem->GetEndOffset() > pItem->GetStartOffset() &&
           pItem->GetStartOffset() != STARTOFFSET_RESUME)
  {
    // Could be a cue item, all items of a cue share the same filename
    // so add the offsets to build the history string
    strHistoryString = StringUtils::Format("{}{}", pItem->GetStartOffset(), pItem->GetEndOffset());
    strHistoryString += pItem->GetPath();
  }
  else
  {
    // Normal directory items
    strHistoryString = pItem->GetPath();
  }

  // remove any filter
  if (CanContainFilter(strHistoryString))
    strHistoryString = RemoveParameterFromPath(strHistoryString, "filter");

  URIUtils::RemoveSlashAtEnd(strHistoryString);
  StringUtils::ToLower(strHistoryString);
}

/*!
 * \brief Set history for path
 *
 * Call this function to create a directory history for the
 * path given by strDirectory.
 */
bool CGUIMediaWindow::SetHistoryForPath(const std::string& strDirectory)
{
  CGUIWindow::ScopedDispatch dispatch(*this);
  const auto priorRequest = m_directoryRequestGeneration;
  const auto priorFilter = m_filterGeneration;
  const auto priorHistory = m_history.GetGeneration();
  CancelDirectoryPreparation();
  if (priorRequest != m_directoryRequestGeneration || priorFilter != m_filterGeneration ||
      priorHistory != m_history.GetGeneration())
    return false;
  const uint64_t requestGeneration = ++m_directoryRequestGeneration;
  const uint64_t filterGeneration = m_filterGeneration;
  const uint64_t historyGeneration = m_history.GetGeneration();
  const std::string currentPath = m_vecItems->GetPath();
  const std::string currentFilterPath = m_strFilterPath;
  auto registeredWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindowShared(GetID());
  // Make sure our shares are configured
  SetupShares();
  if (!strDirectory.empty())
  {
    const CURL url;
    bool cancelled = false;
    auto items = GetDirectoryItems(url, UseFileDirectories(), &cancelled);

    if (requestGeneration != m_directoryRequestGeneration ||
        filterGeneration != m_filterGeneration || historyGeneration != m_history.GetGeneration() ||
        currentPath != m_vecItems->GetPath() || currentFilterPath != m_strFilterPath ||
        !CServiceBroker::GetGUI()->GetWindowManager().IsWindowRegistered(registeredWindow))
      return false;
    if (cancelled)
      return false;

    BuildHistoryForPath(m_history, strDirectory, items.get());
  }
  else
    m_history.ClearPathHistory();
  return true;
}

void CGUIMediaWindow::BuildHistoryForPath(CDirectoryHistory& history,
                                         const std::string& strDirectory,
                                         const CFileItemList* items) const
{
  if (!strDirectory.empty())
  {
    std::string strPath = strDirectory, strParentPath;
    URIUtils::RemoveSlashAtEnd(strPath);
    history.ClearPathHistory();

    bool originalPath = true;
    while (URIUtils::GetParentPath(strPath, strParentPath))
    {
      for (int i = 0; items && i < items->Size(); ++i)
      {
        CFileItemPtr pItem = (*items)[i];
        std::string path(pItem->GetPath());
        URIUtils::RemoveSlashAtEnd(path);
        if (URIUtils::PathEquals(path, strPath))
        {
          std::string strHistory;
          GetDirectoryHistoryString(pItem.get(), strHistory);
          history.SetSelectedItem(strHistory, "");
          URIUtils::AddSlashAtEnd(strPath);
          history.AddPathFront(strPath);
          history.AddPathFront("");

          //history.DumpPathHistory();
          return ;
        }
      }

      if (URIUtils::IsVideoDb(strPath))
      {
        CURL url(strParentPath);
        url.SetOptions(""); // clear any URL options from recreated parent path
        strParentPath = url.Get();
      }

      // set the original path exactly as it was passed in
      if (URIUtils::PathEquals(strPath, strDirectory, true))
        strPath = strDirectory;
      else
        URIUtils::AddSlashAtEnd(strPath);

      history.AddPathFront(strPath, originalPath ? m_strFilterPath : "");
      history.SetSelectedItem(strPath, strParentPath);
      originalPath = false;
      strPath = strParentPath;
      URIUtils::RemoveSlashAtEnd(strPath);
    }

    // A directory without a parent, such as a top-level special:// path, still goes on the stack
    if (originalPath)
      history.AddPathFront(strDirectory, m_strFilterPath);
  }
  else
    history.ClearPathHistory();
}

/*!
 * \brief On media play
 *
 * \note Override if you want to change the default behavior, what is done
 * when the user clicks on a file.
 *
 * This function is called by OnClick()
 */
bool CGUIMediaWindow::OnPlayMedia(int iItem, const std::string &player)
{
  // Reset Playlistplayer, playback started now does
  // not use the playlistplayer.
  CServiceBroker::GetPlaylistPlayer().Reset();
  CServiceBroker::GetPlaylistPlayer().SetCurrentPlaylist(PLAYLIST::Id::TYPE_NONE);
  CFileItemPtr pItem=m_vecItems->Get(iItem);

  CLog::Log(LOGDEBUG, "{} {}", __FUNCTION__, CURL::GetRedacted(pItem->GetPath()));

  bool bResult = false;
  if (NETWORK::IsInternetStream(*pItem) || PLAYLIST::IsPlayList(*pItem))
    bResult = g_application.PlayMedia(*pItem, player, m_guiState->GetPlaylist());
  else
    bResult = g_application.PlayFile(*pItem, player);

  if (pItem->GetStartOffset() == STARTOFFSET_RESUME)
    pItem->SetStartOffset(0);

  return bResult;
}

/*!
 * \brief On play and media queue
 *
 * \note Override if you want to change the default behavior of what is done
 * when the user clicks on a file in a "folder" with similar files.
 *
 * This function is called by OnClick()
 */
bool CGUIMediaWindow::OnPlayAndQueueMedia(const CFileItemPtr& item, const std::string& player)
{
  //play and add current directory to temporary playlist
  PLAYLIST::Id playlistId = m_guiState->GetPlaylist();
  if (playlistId != PLAYLIST::Id::TYPE_NONE)
  {
    // Remove ZIP, RAR files and folders
    CFileItemList playlist;
    playlist.Copy(*m_vecItems, true);
    erase_if(playlist, [](const std::shared_ptr<CFileItem>& i)
             { return i->IsZIP() || i->IsRAR() || i->IsFolder(); });

    // Chosen item
    int mediaToPlay =
        std::distance(playlist.begin(), std::find_if(playlist.begin(), playlist.end(),
                                                     [&item](const std::shared_ptr<CFileItem>& i)
                                                     { return i->GetPath() == item->GetPath(); }));
    /* For .mka albums, all tracks are in the same file so using path as above will always play the
     * first track.  Use the track and disk number to ensure we start playback on the correct track.
     * This only applies to mka or m4b items played back via files view. Music library takes
     * a different play path.
     */
    if (MUSIC::IsAudioBook(*item))
      mediaToPlay = std::distance(
          playlist.begin(), std::find_if(playlist.begin(), playlist.end(),
                                         [&item](const std::shared_ptr<CFileItem>& i)
                                         {
                                           return i->GetMusicInfoTag()->GetTrackAndDiscNumber() ==
                                                  item->GetMusicInfoTag()->GetTrackAndDiscNumber();
                                         }));

    // Add to playlist
    CServiceBroker::GetPlaylistPlayer().ClearPlaylist(playlistId);
    CServiceBroker::GetPlaylistPlayer().Reset();
    CServiceBroker::GetPlaylistPlayer().Add(playlistId, playlist);

    // Save current window and directory to know where the selected item was
    if (m_guiState)
      m_guiState->SetPlaylistDirectory(m_vecItems->GetPath());

    // figure out where we start playback
    if (CServiceBroker::GetPlaylistPlayer().IsShuffled(playlistId))
    {
      int iIndex =
          CServiceBroker::GetPlaylistPlayer().GetPlaylist(playlistId).FindOrder(mediaToPlay);
      CServiceBroker::GetPlaylistPlayer().GetPlaylist(playlistId).Swap(0, iIndex);
      mediaToPlay = 0;
    }

    // play
    CServiceBroker::GetPlaylistPlayer().SetCurrentPlaylist(playlistId);
    CServiceBroker::GetPlaylistPlayer().Play(mediaToPlay, player);
  }
  return true;
}

/*!
 * \brief Update file list
 *
 * Synchronize the fileitems with the playlistplayer
 * also recreates the playlist of the playlistplayer based
 * on the fileitems of the window
 */
void CGUIMediaWindow::UpdateFileList()
{
  int nItem = m_viewControl.GetSelectedItem();
  std::string strSelected;
  if (nItem >= 0)
    strSelected = m_vecItems->Get(nItem)->GetPath();

  FormatAndSort(*m_vecItems);
  UpdateButtons();

  m_viewControl.SetItems(*m_vecItems);
  m_viewControl.SetSelectedItem(strSelected);

  //  set the currently playing item as selected, if its in this directory
  if (m_guiState.get() && m_guiState->IsCurrentPlaylistDirectory(m_vecItems->GetPath()))
  {
    PLAYLIST::Id playlistId = m_guiState->GetPlaylist();
    int nSong = CServiceBroker::GetPlaylistPlayer().GetCurrentItemIdx();
    CFileItem playlistItem;
    if (nSong > -1 && playlistId != PLAYLIST::Id::TYPE_NONE)
      playlistItem = *CServiceBroker::GetPlaylistPlayer().GetPlaylist(playlistId)[nSong];

    CServiceBroker::GetPlaylistPlayer().ClearPlaylist(playlistId);
    CServiceBroker::GetPlaylistPlayer().Reset();

    for (int i = 0; i < m_vecItems->Size(); i++)
    {
      CFileItemPtr pItem = m_vecItems->Get(i);
      if (pItem->IsFolder())
        continue;

      if (!PLAYLIST::IsPlayList(*pItem) && !pItem->IsZIP() && !pItem->IsRAR())
        CServiceBroker::GetPlaylistPlayer().Add(playlistId, pItem);

      if (pItem->GetPath() == playlistItem.GetPath() &&
          pItem->GetStartOffset() == playlistItem.GetStartOffset())
        CServiceBroker::GetPlaylistPlayer().SetCurrentItemIdx(
            CServiceBroker::GetPlaylistPlayer().GetPlaylist(playlistId).size() - 1);
    }
  }
}

void CGUIMediaWindow::OnDeleteItem(int iItem)
{
  if ( iItem < 0 || iItem >= m_vecItems->Size()) return;
  CFileItemPtr item = m_vecItems->Get(iItem);

  if (PLAYLIST::IsPlayList(*item))
    item->SetFolder(false);

  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  if (profileManager->GetCurrentProfile().getLockMode() != LockMode::EVERYONE &&
      profileManager->GetCurrentProfile().filesLocked())
  {
    if (!g_passwordManager.IsMasterLockUnlocked(true))
      return;
  }

  if (!CFileUtils::DeleteItemWithConfirm(item))
    return;

  Refresh(true);
  m_viewControl.SetSelectedItem(iItem);
}

void CGUIMediaWindow::OnRenameItem(int iItem)
{
  if (iItem < 0 || iItem >= m_vecItems->Size())
    return;

  const std::shared_ptr<CProfileManager> profileManager = CServiceBroker::GetSettingsComponent()->GetProfileManager();

  if (profileManager->GetCurrentProfile().getLockMode() != LockMode::EVERYONE &&
      profileManager->GetCurrentProfile().filesLocked())
  {
    if (!g_passwordManager.IsMasterLockUnlocked(true))
      return;
  }

  if (!CFileUtils::RenameFile(m_vecItems->Get(iItem)->GetPath()))
    return;

  Refresh(true);
  m_viewControl.SetSelectedItem(iItem);
}

void CGUIMediaWindow::OnInitWindow()
{
  // initial fetch is done unthreaded to ensure the items are setup prior to skin animations kicking off
  m_backgroundLoad = false;

  const bool restoringPlaybackListing = HasRetainedPlaybackListing();
  m_retainedPlaybackListing.reset();
  const uint64_t generation = m_directoryRequestGeneration;
  const auto registeredWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindowShared(GetID());
  if (restoringPlaybackListing)
  {
    // Rebind the existing published data after control resource allocation.
    // Do not rebuild directory history, filter, or view state on this return.
    UpdateButtons();
    m_viewControl.SetItems(*m_vecItems);
    if (generation == m_directoryRequestGeneration)
      m_publishedDirectoryGeneration = generation;
  }

  // the start directory may change during Refresh
  bool updateStartDirectory = !restoringPlaybackListing &&
                              URIUtils::PathEquals(m_vecItems->GetPath(), m_startDirectory, true);

  // we have python scripts hooked in everywhere :(
  // those scripts may open windows and we can't open a window
  // while opening this one.
  // for plugin sources delay call to Refresh
  const bool deferVideoPluginRefresh =
      GetID() == WINDOW_VIDEO_NAV && URIUtils::IsPlugin(m_vecItems->GetPath());
  const std::string refreshPath = deferVideoPluginRefresh ? m_vecItems->GetPath() : std::string{};
  // SetHistoryForPath advances the directory generation once for this very
  // activation. Authorize precisely that advance, not any nested navigation
  // that may run during history preparation or the window load actions.
  const uint64_t refreshGeneration = generation + (updateStartDirectory ? 1 : 0);
  if (!URIUtils::IsPlugin(m_vecItems->GetPath()))
  {
    Refresh();
  }
  else if (!deferVideoPluginRefresh)
  {
    CGUIMessage msg(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_INVALID, PLUGIN_REFRESH_DELAY);
    CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg, GetID());
  }

  if (updateStartDirectory)
  {
    // reset the start directory to the path of the items
    m_startDirectory = m_vecItems->GetPath();

    // reset the history based on the path of the items
    SetHistoryForPath(m_startDirectory);
  }

  m_backgroundLoad = true;

  CGUIWindow::OnInitWindow();

  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  if (deferVideoPluginRefresh && refreshGeneration == m_directoryRequestGeneration &&
      refreshPath == m_vecItems->GetPath() && manager.IsWindowRegistered(registeredWindow) &&
      IsActive() && !g_application.IsStopping())
  {
    // This is not a second WINDOW_INIT: in particular it must not acquire
    // another video database open reference or re-run derived initialization.
    m_pendingPluginRefresh = std::make_shared<CFileItem>();
    CGUIMessage msg(GUI_MSG_MEDIA_WINDOW_REFRESH, GetID(), 0, refreshGeneration,
                    restoringPlaybackListing ? 1 : 0, m_pendingPluginRefresh);
    msg.SetStringParam(refreshPath);
    manager.SendThreadMessage(msg, GetID());
  }
}

bool CGUIMediaWindow::HasRetainedPlaybackListing() const
{
  return m_retainedPlaybackListing &&
         m_retainedPlaybackListing->generation == m_directoryRequestGeneration &&
         m_retainedPlaybackListing->path == m_vecItems->GetPath();
}

void CGUIMediaWindow::OnWindowCloseRequested(int nextWindowID)
{
  CancelDirectoryPreparation();
  const bool retain = GetID() == WINDOW_VIDEO_NAV && nextWindowID == WINDOW_FULLSCREEN_VIDEO &&
                      m_publishedDirectoryGeneration &&
                      *m_publishedDirectoryGeneration == m_directoryRequestGeneration &&
                      URIUtils::IsPlugin(m_vecItems->GetPath()) && !m_canFilterAdvanced &&
                      m_filter.IsEmpty() && !CURL(m_vecItems->GetPath()).HasOption("filter") &&
                      !CURL(m_strFilterPath).HasOption("filter") && !g_application.IsStopping();
  ++m_directoryRequestGeneration;
  m_pendingPluginRefresh.reset();
  m_publishedDirectoryGeneration.reset();
  m_retainedPlaybackListing.reset();
  if (retain)
    m_retainedPlaybackListing = PlaybackListing{m_vecItems->GetPath(), m_directoryRequestGeneration};
}

void CGUIMediaWindow::OnDeinitWindow(int nextWindowID)
{
  CancelDirectoryPreparation();
  const bool retain = nextWindowID == WINDOW_FULLSCREEN_VIDEO && HasRetainedPlaybackListing();
  ++m_directoryRequestGeneration;
  m_pendingPluginRefresh.reset();
  m_publishedDirectoryGeneration.reset();
  if (retain)
    m_retainedPlaybackListing->generation = m_directoryRequestGeneration;
  else
    m_retainedPlaybackListing.reset();
  CGUIWindow::OnDeinitWindow(nextWindowID);
}

void CGUIMediaWindow::SaveControlStates()
{
  CGUIWindow::SaveControlStates();
  SaveSelectedItemInHistory();
}

void CGUIMediaWindow::RestoreControlStates()
{
  CGUIWindow::RestoreControlStates();
  RestoreSelectedItemFromHistory();
}

CGUIControl *CGUIMediaWindow::GetFirstFocusableControl(int id)
{
  if (m_viewControl.HasControl(id))
    id = m_viewControl.GetCurrentControl();
  return CGUIWindow::GetFirstFocusableControl(id);
}

void CGUIMediaWindow::SetupShares()
{
  // Setup shares and filemasks for this window
  CFileItemList items;
  CGUIViewState* viewState=CGUIViewState::GetViewState(GetID(), items);
  if (viewState)
  {
    m_rootDir.SetMask(viewState->GetExtensions());
    m_rootDir.SetSources(viewState->GetSources());
    delete viewState;
  }
}

void CGUIMediaWindow::ExecutePluginContextMenuAction(const std::string& action)
{
  CGUIWindow::ScopedDispatch dispatch(*this);
  // Preserve synchronous builtin dispatch and the legacy acquisition policy for
  // unaudited callers. A nested explicit plugin update has its own asynchronous
  // admission/publication contract and does not need a synchronous fetch.
  struct ScopedPolicy
  {
    bool& background;
    std::optional<uint64_t>& admission;
    bool previousBackground;
    std::optional<uint64_t> previousAdmission;
    ~ScopedPolicy()
    {
      background = previousBackground;
      admission = previousAdmission;
    }
  } policy{m_backgroundLoad, m_contextMenuMessageGeneration, m_backgroundLoad,
           m_contextMenuMessageGeneration};
  if (m_backgroundLoad && GetID() == WINDOW_VIDEO_NAV && IsActive() &&
      URIUtils::IsPlugin(m_vecItems->GetPath()) && !m_canFilterAdvanced && m_filter.IsEmpty() &&
      !CURL(m_vecItems->GetPath()).HasOption("filter") && !CURL(m_strFilterPath).HasOption("filter"))
    m_contextMenuMessageGeneration = m_directoryRequestGeneration;
  m_backgroundLoad = false;
  CServiceBroker::GetAppMessenger()->SendMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr, action);
}

bool CGUIMediaWindow::OnPopupMenu(int itemIdx)
{
  auto InRange = [](size_t i, std::pair<size_t, size_t> range){ return i >= range.first && i < range.second; };

  if (itemIdx < 0 || itemIdx >= m_vecItems->Size())
    return false;

  auto item = m_vecItems->Get(itemIdx);
  if (!item)
    return false;

  CContextButtons buttons;

  //Add items from plugin
  {
    int i = 0;
    while (item->HasProperty(StringUtils::Format("contextmenulabel({})", i)))
    {
      buttons.emplace_back(
          ~buttons.size(),
          item->GetProperty(StringUtils::Format("contextmenulabel({})", i)).asString());
      ++i;
    }
  }
  auto pluginMenuRange = std::make_pair(static_cast<size_t>(0), buttons.size());

  //Add the global menu
  auto globalMenu = CServiceBroker::GetContextMenuManager().GetItems(*item, CContextMenuManager::MAIN);
  auto globalMenuRange = std::make_pair(buttons.size(), buttons.size() + globalMenu.size());
  for (const auto& menu : globalMenu)
    buttons.emplace_back(~buttons.size(), menu->GetLabel(*item));

  //Add legacy items from windows
  auto buttonsSize = buttons.size();
  GetContextButtons(itemIdx, buttons);
  auto windowMenuRange = std::make_pair(buttonsSize, buttons.size());

  //Add addon menus
  auto addonMenu = CServiceBroker::GetContextMenuManager().GetAddonItems(*item, CContextMenuManager::MAIN);
  auto addonMenuRange = std::make_pair(buttons.size(), buttons.size() + addonMenu.size());
  for (const auto& menu : addonMenu)
    buttons.emplace_back(~buttons.size(), menu->GetLabel(*item));

  if (buttons.empty())
    return true;

  int idx = CGUIDialogContextMenu::Show(buttons);
  if (idx < 0 || idx >= static_cast<int>(buttons.size()))
    return false;

  if (InRange(static_cast<size_t>(idx), pluginMenuRange))
  {
    ExecutePluginContextMenuAction(
        item->GetProperty(StringUtils::Format("contextmenuaction({})", idx - pluginMenuRange.first))
            .asString());
    return true;
  }

  if (InRange(idx, windowMenuRange))
    return OnContextButton(itemIdx, static_cast<CONTEXT_BUTTON>(buttons[idx].first));

  if (InRange(idx, globalMenuRange))
    return CONTEXTMENU::LoopFrom(*globalMenu[idx - globalMenuRange.first], item);

  return CONTEXTMENU::LoopFrom(*addonMenu[idx - addonMenuRange.first], item);
}

const CGUIViewState *CGUIMediaWindow::GetViewState() const
{
  return m_guiState.get();
}

const CFileItemList& CGUIMediaWindow::CurrentDirectory() const
{
  return *m_vecItems;
}

bool CGUIMediaWindow::WaitForNetwork() const
{
  if (CServiceBroker::GetNetwork().IsAvailable())
    return true;

  CGUIDialogProgress *progress = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(WINDOW_DIALOG_PROGRESS);
  if (!progress)
    return true;

  CURL url(m_vecItems->GetPath());
  progress->SetHeading(CVariant{1040}); // Loading Directory
  progress->SetLine(1, CVariant{url.GetWithoutUserDetails()});
  progress->ShowProgressBar(false);
  progress->Open();
  while (!CServiceBroker::GetNetwork().IsAvailable())
  {
    progress->Progress();
    if (progress->IsCanceled())
    {
      progress->Close();
      return false;
    }
  }
  progress->Close();
  return true;
}

bool CGUIMediaWindow::ResolveDirectoryFilter(const std::string& directory,
                                            const CFileItemList& items,
                                            bool updateFilterPath,
                                            const ParentNavigation* parent,
                                            DirectoryFilterState& state)
{
  // Resolve the candidate against the destination, not the published window.
  // Parent traversal carries its projected filter path without consuming history.
  state.path = parent ? parent->filterPath : m_strFilterPath;
  bool canContain = CanContainFilter(directory);
  std::string encoded;
  const CURL url(directory);
  if (canContain && url.HasOption("filter"))
    encoded = url.GetOption("filter");
  if (updateFilterPath || state.path.empty())
    state.path = items.HasProperty(PROPERTY_PATH_DB)
                     ? items.GetProperty(PROPERTY_PATH_DB).asString()
                     : items.GetPath();
  canContain = canContain || CanContainFilter(state.path);
  CURL filterUrl(state.path);
  if (canContain && encoded.empty() && filterUrl.HasOption("filter"))
    encoded = filterUrl.GetOption("filter");
  if (canContain && !encoded.empty())
  {
    if (!state.filter.LoadFromJson(encoded))
    {
      // A malformed inherited rule must not publish a different, unfiltered listing.
      CLog::Log(LOGWARNING, "Inherited directory filter is invalid; retaining current listing");
      return false;
    }
    filterUrl.SetOption("filter", encoded);
    state.path = filterUrl.Get();
  }
  state.enabled = CheckFilterAdvanced(items, state.path);
  if (state.enabled)
    state.filter.SetType(items.GetContent());
  return true;
}

bool CGUIMediaWindow::NeedsDirectoryFilterQuery(const DirectoryFilterState& state)
{
  return state.enabled && (!state.filter.IsEmpty() || CURL(state.path).HasOption("filter"));
}

bool CGUIMediaWindow::QueryDirectoryFilter(DirectoryFilterState& state,
                                           const AdvancedFilterQuery& query)
{
  try
  {
    auto result = std::make_unique<CFileItemList>();
    if (!query || !query(state.filter, *result, state.path))
      return false;
    state.result = std::move(result);
    return true;
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "Inherited directory filter preparation failed");
    return false;
  }
}

bool CGUIMediaWindow::PrepareDirectoryFilter(const std::string& directory,
                                            const CFileItemList& items,
                                            bool updateFilterPath,
                                            const ParentNavigation* parent,
                                            DirectoryFilterState& state)
{
  // Legacy callers still require a synchronous successful-publication result.
  if (!ResolveDirectoryFilter(directory, items, updateFilterPath, parent, state))
    return false;
  if (!NeedsDirectoryFilterQuery(state))
    return true;
  try
  {
    return QueryDirectoryFilter(state, CreateAdvancedFilterQuery());
  }
  catch (...)
  {
    CLog::Log(LOGERROR, "Inherited directory filter query factory failed");
    return false;
  }
}

CGUIMediaWindow::AdvancedFilterQuery CGUIMediaWindow::CreateAdvancedFilterQuery()
{
  return [](const PLAYLIST::CSmartPlaylist& filter, CFileItemList& items,
            const std::string& path)
  { return XFILE::CSmartPlaylistDirectory::GetDirectory(filter, items, path, true); };
}

bool CGUIMediaWindow::BeginAdvancedFilterPreparation(const std::string& draft)
{
  if (!m_canFilterAdvanced || !IsActive() || g_application.IsStopping())
    return false;
  PLAYLIST::CSmartPlaylist parsed;
  if (!parsed.LoadFromJson(draft) || parsed.GetType() != m_filter.GetType())
    return false;
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto window = manager.GetWindowShared(GetID());
  if (window.get() != this)
    return false;
  const auto directoryGeneration = m_directoryRequestGeneration;
  const auto filterGeneration = m_filterGeneration;
  const auto historyGeneration = m_history.GetGeneration();
  CancelDirectoryPreparation(std::source_location::current(), false);
  if (!manager.IsWindowRegistered(window) || !IsActive() ||
      directoryGeneration != m_directoryRequestGeneration ||
      filterGeneration != m_filterGeneration || historyGeneration != m_history.GetGeneration())
    return false;
  auto request = std::make_shared<AdvancedFilterRequest>();
  request->window = window;
  request->draft = draft;
  request->path = m_vecItems->GetPath();
  request->filterPath = m_strFilterPath;
  request->directoryGeneration = directoryGeneration;
  request->filterGeneration = ++m_filterGeneration;
  request->historyGeneration = historyGeneration;
  request->query = CreateAdvancedFilterQuery();
  m_advancedFilterPending = request;
  StartAdvancedFilterPreparation();
  return true;
}

void CGUIMediaWindow::StartAdvancedFilterPreparation()
{
  if (m_advancedFilterWorker || !m_advancedFilterPending || g_application.IsStopping())
    return;
  auto request = m_advancedFilterPending;
  auto* manager = &CServiceBroker::GetGUI()->GetWindowManager();
  const int id = GetID();
  m_advancedFilterWorker = request;
  // The worker owns only the serialized draft, path and private result. No
  // window, current list, dialog or published rule graph is accessed here.
  if (!QueueDirectoryPreparation([request, manager, id]
      {
        try
        {
          PLAYLIST::CSmartPlaylist filter;
          auto result = std::make_unique<CFileItemList>();
          if (filter.LoadFromJson(request->draft) && request->query &&
              request->query(filter, *result, request->filterPath))
            request->result = std::move(result);
        }
        catch (...)
        {
          CLog::Log(LOGERROR, "Advanced filter preparation failed");
        }
        CGUIMessage ready(GUI_MSG_MEDIA_WINDOW_ADVANCED_FILTER_READY, id, 0, 0, 0,
                          request->token);
        manager->SendThreadMessage(ready, id);
      }))
  {
    m_advancedFilterWorker.reset();
    if (m_advancedFilterPending == request)
      m_advancedFilterPending.reset();
  }
}

void CGUIMediaWindow::CompleteAdvancedFilterPreparation(const CGUIMessage& message)
{
  if (!m_advancedFilterWorker || message.GetItem() != m_advancedFilterWorker->token)
    return;
  auto request = std::move(m_advancedFilterWorker);
  CGUIWindow::ScopedDispatch dispatch(*this);
  if (m_advancedFilterPending == request)
  {
    m_advancedFilterPending.reset();
    auto window = request->window.lock();
    auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
    if (!g_application.IsStopping() && IsActive() && window.get() == this &&
        manager.IsWindowRegistered(window) && m_canFilterAdvanced &&
        request->directoryGeneration == m_directoryRequestGeneration &&
        request->filterGeneration == m_filterGeneration &&
        request->historyGeneration == m_history.GetGeneration() &&
        request->path == m_vecItems->GetPath() && request->filterPath == m_strFilterPath)
    {
      PLAYLIST::CSmartPlaylist proposed;
      if (request->result && proposed.LoadFromJson(request->draft) &&
          ApplyFilterItems(GetProperty("filter").asString(), request->result.get(), &proposed))
      {
        UpdateButtons();
        CLog::Log(LOGDEBUG, "OWNERSHIP advanced_filter generation={} published",
                  request->filterGeneration);
      }
      else
        CLog::Log(LOGDEBUG, "OWNERSHIP advanced_filter generation={} rejected",
                  request->filterGeneration);
    }
  }
  // Edits arriving while SQL runs are coalesced to the newest private draft.
  StartAdvancedFilterPreparation();
}

void CGUIMediaWindow::OnFilterItems(const std::string& filter)
{
  CancelDirectoryPreparation();
  const auto filterGeneration = ++m_filterGeneration;
  const auto directoryGeneration = m_directoryRequestGeneration;
  const auto historyGeneration = m_history.GetGeneration();
  CFileItemList result;
  CFileItemList* advancedResult = nullptr;
  // Legacy text-filter edits on an accepted advanced listing execute here. Never treat a
  // failed query as an empty successful result or clear the view on failure.
  if (m_canFilterAdvanced && (!m_filter.IsEmpty() || CURL(m_strFilterPath).HasOption("filter")))
  {
    auto query = CreateAdvancedFilterQuery();
    if (!query || !query(m_filter, result, m_strFilterPath))
    {
      CLog::Log(LOGWARNING, "Advanced filter query failed; retaining current items");
      return;
    }
    advancedResult = &result;
  }
  if (directoryGeneration == m_directoryRequestGeneration &&
      filterGeneration == m_filterGeneration && historyGeneration == m_history.GetGeneration())
    ApplyFilterItems(filter, advancedResult, nullptr);
}

bool CGUIMediaWindow::ApplyFilterItems(const std::string& filter,
                                       CFileItemList* advancedResult,
                                       const PLAYLIST::CSmartPlaylist* proposedFilter)
{
  const uint64_t filterGeneration = m_filterGeneration;
  const uint64_t requestGeneration = m_directoryRequestGeneration;
  const uint64_t historyGeneration = m_history.GetGeneration();
  const auto registeredWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindowShared(GetID());
  const auto isCurrent = [&]
  {
    const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
    return requestGeneration == m_directoryRequestGeneration &&
           filterGeneration == m_filterGeneration && historyGeneration == m_history.GetGeneration() &&
           (!registeredWindow || manager.IsWindowRegistered(registeredWindow));
  };

  const int selected = m_viewControl.GetSelectedItem();
  CFileItemPtr previousSelection;
  if (selected >= 0 && selected < m_vecItems->Size())
    previousSelection = m_vecItems->Get(selected);

  CFileItemList items;
  items.Copy(*m_vecItems, false); // use the original path - it'll likely be relied on for other things later.
  // The worker never sees these live item identities. Preserve them for the
  // owner-side metadata/thumbnail updates, as in ordinary list filtering.
  items.Append(*m_unfilteredItems);
  bool filtered = GetFilteredItems(filter, items, advancedResult);
  if (!isCurrent())
    return false;

  std::string filterPath = m_strFilterPath;

  // if the filter has changed, get the new filter path
  if ((filtered || advancedResult) && m_canFilterAdvanced)
  {
    if (items.HasProperty(PROPERTY_PATH_DB))
      filterPath = items.GetProperty(PROPERTY_PATH_DB).asString();
    // only set m_strFilterPath if it hasn't been set before
    // otherwise we might overwrite it with a non-filter path
    // in case GetFilteredItems() returns true even though no
    // db-based filter (e.g. watched filter) has been applied
    else if (filterPath.empty())
      filterPath = items.GetPath();
  }

  GetGroupedItems(items);
  if (!isCurrent())
    return false;
  FormatAndSort(items);
  if (!isCurrent())
    return false;

  CFileItemPtr currentItem;
  std::string currentItemPath;
  if (previousSelection)
  {
    currentItem = previousSelection;
    currentItemPath = currentItem->GetPath();
  }

  // get the "filter" option
  std::string filterOption;
  CURL filterUrl(filterPath);
  if (filterUrl.HasOption("filter"))
    filterOption = filterUrl.GetOption("filter");

  if ((filtered || advancedResult) && m_canFilterAdvanced)
  {
    // to be able to select the same item as before we need to adjust
    // the path of the item i.e. add or remove the "filter=" URL option
    // but that's only necessary for folder items
    if (currentItem.get() && currentItem->IsFolder())
    {
      CURL curUrl(currentItemPath), newUrl(filterPath);
      if (newUrl.HasOption("filter"))
        curUrl.SetOption("filter", newUrl.GetOption("filter"));
      else if (curUrl.HasOption("filter"))
        curUrl.RemoveOption("filter");

      currentItemPath = curUrl.Get();
    }
  }

  // The idea here is to ensure we have something to focus if our file list
  // is empty.  As such, this check MUST be last and ignore the hide parent
  // fileitems settings.
  if (items.IsEmpty())
  {
    CFileItemPtr pItem(new CFileItem(".."));
    pItem->SetPath(m_history.GetParentPath());
    pItem->SetFolder(true);
    pItem->SetIsShareOrDrive(false);
    items.AddFront(pItem, 0);
  }

  if (!isCurrent())
    return false;
  m_viewControl.Clear();
  if (!isCurrent())
    return false;
  // apply the "filter" option to any folder item so that
  // the filter can be passed down to the sub-directory
  for (int index = 0; index < items.Size(); index++)
  {
    CFileItemPtr pItem = items.Get(index);
    // if the item is a folder we need to copy the path of
    // the filtered item to be able to keep the applied filters
    if (pItem->IsFolder())
    {
      CURL itemUrl(pItem->GetPath());
      if (!filterOption.empty())
        itemUrl.SetOption("filter", filterOption);
      else
        itemUrl.RemoveOption("filter");
      pItem->SetPath(itemUrl.Get());
    }
  }

  if (proposedFilter)
    m_filter = *proposedFilter;
  m_strFilterPath = std::move(filterPath);
  SetProperty("filter", filter);
  m_vecItems->ClearItems();
  m_vecItems->ClearSortState();
  m_vecItems->Append(items);

  // and update our view control + buttons
  m_viewControl.SetItems(*m_vecItems);
  if (!isCurrent())
    return false;
  m_viewControl.SetSelectedItem(currentItemPath);
  return isCurrent();
}

bool CGUIMediaWindow::GetFilteredItems(const std::string& filter, CFileItemList& items,
                                       CFileItemList* advancedResult)
{
  bool result = false;
  if (m_canFilterAdvanced && advancedResult)
    result = GetAdvanceFilteredItems(items, *advancedResult);

  std::string trimmedFilter(filter);
  StringUtils::TrimLeft(trimmedFilter);
  StringUtils::ToLower(trimmedFilter);

  if (trimmedFilter.empty())
    return result;

  CFileItemList filteredItems(items.GetPath()); // use the original path - it'll likely be relied on for other things later.
  bool numericMatch = StringUtils::IsNaturalNumber(trimmedFilter);
  for (int i = 0; i < items.Size(); i++)
  {
    CFileItemPtr item = items.Get(i);
    if (item->IsParentFolder())
    {
      filteredItems.Add(item);
      continue;
    }
    //! @todo Need to update this to get all labels, ideally out of the displayed info (ie from m_layout and m_focusedLayout)
    //! though that isn't practical.  Perhaps a better idea would be to just grab the info that we should filter on based on
    //! where we are in the library tree.
    //! Another idea is tying the filter string to the current level of the tree, so that going deeper disables the filter,
    //! but it's re-enabled on the way back out.
    std::string match;
    /*    if (item->GetFocusedLayout())
     match = item->GetFocusedLayout()->GetAllText();
     else if (item->GetLayout())
     match = item->GetLayout()->GetAllText();
     else*/
    match = item->GetLabel(); // Filter label only for now

    if (numericMatch)
      StringUtils::WordToDigits(match);

    size_t pos = StringUtils::FindWords(match, trimmedFilter);
    if (pos != std::string::npos)
      filteredItems.Add(item);
  }

  items.ClearItems();
  items.Append(filteredItems);

  return items.GetObjectCount() > 0;
}

bool CGUIMediaWindow::GetAdvanceFilteredItems(CFileItemList& items, CFileItemList& resultItems)
{
  // put together a lookup map for faster path comparison
  std::map<std::string, CFileItemPtr> lookup;
  for (int j = 0; j < resultItems.Size(); j++)
  {
    std::string itemPath = CURL(resultItems[j]->GetPath()).GetWithoutOptions();
    StringUtils::ToLower(itemPath);

    lookup[itemPath] = resultItems[j];
  }

  // loop through all the original items and find
  // those which are still part of the filter
  CFileItemList filteredItems;
  for (int i = 0; i < items.Size(); i++)
  {
    CFileItemPtr item = items.Get(i);
    if (item->IsParentFolder())
    {
      filteredItems.Add(item);
      continue;
    }

    // check if the item is part of the resultItems list
    // by comparing their paths (but ignoring any special
    // options because they differ from filter to filter)
    std::string path = CURL(item->GetPath()).GetWithoutOptions();
    StringUtils::ToLower(path);

    std::map<std::string, CFileItemPtr>::iterator itItem = lookup.find(path);
    if (itItem != lookup.end())
    {
      // add the item to the list of filtered items
      filteredItems.Add(item);

      // remove the item from the lists
      resultItems.Remove(itItem->second.get());
      lookup.erase(itItem);
    }
  }

  if (resultItems.Size() > 0)
    CLog::Log(LOGWARNING, "CGUIMediaWindow::GetAdvanceFilteredItems(): {} unknown items",
              resultItems.Size());

  items.ClearItems();
  items.Append(filteredItems);
  items.SetPath(resultItems.GetPath());
  if (resultItems.HasProperty(PROPERTY_PATH_DB))
    items.SetProperty(PROPERTY_PATH_DB, resultItems.GetProperty(PROPERTY_PATH_DB));
  return true;
}

bool CGUIMediaWindow::IsFiltered()
{
  return (!m_canFilterAdvanced && !GetProperty("filter").empty()) ||
         (m_canFilterAdvanced && !m_filter.IsEmpty());
}

bool CGUIMediaWindow::IsSameStartFolder(const std::string &dir)
{
  const std::string startFolder = GetStartFolder(dir);
  return URIUtils::PathHasParent(m_vecItems->GetPath(), startFolder);
}

bool CGUIMediaWindow::Filter(bool advanced /* = true */)
{
  // basic filtering
  if (!m_canFilterAdvanced || !advanced)
  {
    const CGUIControl *btnFilter = GetControl(CONTROL_BTN_FILTER);
    if (btnFilter && btnFilter->GetControlType() == CGUIControl::GUICONTROL_EDIT)
    { // filter updated
      CGUIMessage selected(GUI_MSG_ITEM_SELECTED, GetID(), CONTROL_BTN_FILTER);
      OnMessage(selected);
      OnFilterItems(selected.GetLabel());
      UpdateButtons();
      return true;
    }
    if (GetProperty("filter").empty())
    {
      std::string filter = GetProperty("filter").asString();
      CGUIKeyboardFactory::ShowAndGetFilter(filter, false);
      SetProperty("filter", filter);
    }
    else
    {
      OnFilterItems("");
      UpdateButtons();
    }
  }
  // advanced filtering
  else
  {
    m_advancedFilterEditToken = std::make_shared<CFileItem>();
    m_advancedFilterEditGeneration = m_directoryRequestGeneration;
    CGUIDialogMediaFilter::ShowAndEditMediaFilter(m_strFilterPath, m_filter, GetID(),
                                                m_advancedFilterEditToken);
  }

  return true;
}

std::string CGUIMediaWindow::GetStartFolder(const std::string &dir)
{
  if (StringUtils::EqualsNoCase(dir, "$root") ||
      StringUtils::EqualsNoCase(dir, "root"))
    return "";

  // Let plugins handle their own urls themselves
  if (StringUtils::StartsWith(dir, "plugin://"))
    return dir;

//! @todo This ifdef block probably belongs somewhere else. Move it to a better place!
#if defined(TARGET_ANDROID)
  // Hack for Android items (numbered id's) on the leanback screen
  std::string path;
  std::string fileName;
  URIUtils::Split(dir, path, fileName);
  URIUtils::RemoveExtension(fileName);
  if (StringUtils::IsInteger(fileName))
    return path;
#endif

  return dir;
}

std::string CGUIMediaWindow::RemoveParameterFromPath(const std::string &strDirectory, const std::string &strParameter)
{
  CURL url(strDirectory);
  if (url.HasOption(strParameter))
  {
    url.RemoveOption(strParameter);
    return url.Get();
  }

  return strDirectory;
}

bool CGUIMediaWindow::ProcessRenderLoop(bool renderOnly)
{
  return CServiceBroker::GetGUI()->GetWindowManager().ProcessRenderLoop(renderOnly);
}

std::unique_ptr<CFileItemList> CGUIMediaWindow::GetDirectoryItems(const CURL& url,
                                                                  bool useDir,
                                                                  bool* cancelled)
{
  if (cancelled)
    *cancelled = false;
  auto* gui = CServiceBroker::GetGUI();
  if (!gui || g_application.IsStopping())
    return {};
  const auto registeredWindow = gui->GetWindowManager().GetWindowShared(GetID());
  CancelForegroundDirectoryRequest();
  const uint64_t requestGeneration = m_directoryRequestGeneration;
  const uint64_t filterGeneration = m_filterGeneration;
  const uint64_t historyGeneration = m_history.GetGeneration();
  const bool backgroundLoad = m_backgroundLoad;
  // Only plugin acquisition opts into independent retirement in this cutover.
  // Other filesystem backends retain the existing stack-owned busy waiter.
  const bool jobBacked = backgroundLoad && url.IsProtocol("plugin");
  const bool hasCapacity = HasForegroundDirectoryCapacity();
  if (jobBacked && !hasCapacity)
  {
    // Admit at most one replacement alongside one retiring predecessor. A
    // further request is cancelled rather than queued behind obsolete work.
    if (cancelled)
      *cancelled = true;
    return {};
  }
  auto directory = CreateForegroundDirectoryRequest();
  if (!directory)
    return {};
  auto request = std::make_shared<ForegroundDirectoryRequest>(
      std::move(directory), url, useDir, backgroundLoad, GetID());
  m_foregroundDirectoryRequest = request;
  s_foregroundDirectoryRequests.emplace_back(request);

  // A nested navigation may replace this slot during an interactive wait.
  // Its request must not be cleared when the superseded caller unwinds.
  struct ScopedRequest
  {
    std::shared_ptr<ForegroundDirectoryRequest>& slot;
    const std::shared_ptr<ForegroundDirectoryRequest>& request;
    bool* cancelled;
    ~ScopedRequest()
    {
      if (cancelled)
        *cancelled = request->request.WasCancelled();
      if (slot == request)
        slot.reset();
    }
  } scoped{m_foregroundDirectoryRequest, request, cancelled};

  const auto isCurrent = [&]
  {
    return !g_application.IsStopping() && gui == CServiceBroker::GetGUI() &&
           m_foregroundDirectoryRequest == request && !request->request.WasCancelled() &&
           requestGeneration == m_directoryRequestGeneration &&
           filterGeneration == m_filterGeneration && historyGeneration == m_history.GetGeneration() &&
           gui->GetWindowManager().IsWindowRegistered(registeredWindow);
  };

  if (backgroundLoad)
  {
    // Keep the existing foreground busy/cancel UI and interactive requirements
    // retry. Unlike the stack-owned busy waiter, the job retains the request
    // until physical retirement even after logical cancellation returns.
    const auto runAttempt = [&]
    {
      if (!isCurrent())
        return false;
      if (!jobBacked)
        return CGUIDialogBusy::Wait(&request->request, 100, true,
                                    CGUIDialogBusy::InitialWaitPolicy::ADMIT_EXTERNAL_CALLS) &&
               isCurrent();
      if (!QueueForegroundDirectoryAttempt(request))
        return false;

      if (!WaitForForegroundDirectoryPreparation(request->completed) ||
          !request->completed.Wait(0ms) || !isCurrent())
      {
        request->Cancel();
        return false;
      }
      return true;
    };
    if (!runAttempt())
      return {};
    if (!request->request.GetResult())
    {
      const auto impl = request->request.GetDirImpl();
      if (CServiceBroker::GetAppMessenger()->IsProcessThread() && impl &&
          !impl->ProcessRequirements())
        return {};
      if (!runAttempt())
        return {};
    }
  }
  else
  {
    // Initialization and built-in context actions retain synchronous completion
    // and owner-side interactive requirements, but share request identity and
    // cancellation with the foreground job path.
    if (!g_application.RunWithExternalCalls([&]
        {
          request->request.Run();
          return request->request.GetResult();
        }))
      return {};
  }

  if (!isCurrent())
    return {};
  std::unique_ptr<XFILE::CDirectoryCache::PendingWrite> cacheWrite;
  auto items = request->request.TakeResult(&cacheWrite);
  if (!items || !isCurrent())
    return {};
  if (cacheWrite)
    g_directoryCache.PublishWrite(*cacheWrite);
  return items;
}

void CGUIMediaWindow::RemoveDiscCache(const std::string& directory) const
{
  CFileItemList items;
  items.SetPath(directory);
  items.RemoveDiscCache(GetID());

  // Deeper clean when the window navigated the videodb directory
  // There may be nested folders for movie sets or versions
  if (!URIUtils::IsVideoDb(directory) || !m_history.IsInHistory(directory))
    return;

  CDirectoryHistory history = m_history;
  for (std::string histPath = history.RemoveParentPath(); !histPath.empty();
       histPath = history.RemoveParentPath())
  {
    if (histPath != directory)
    {
      items.SetPath(histPath);
      items.RemoveDiscCache(GetID());
    }
  }
}
