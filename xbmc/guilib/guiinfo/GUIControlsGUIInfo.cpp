/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/guiinfo/GUIControlsGUIInfo.h"

#include "FileItem.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "dialogs/GUIDialogKeyboardGeneric.h"
#include "dialogs/GUIDialogNumeric.h"
#include "dialogs/GUIDialogProgress.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIBaseContainer.h"
#include "guilib/GUIFixedListContainer.h"
#include "guilib/GUIListContainer.h"
#include "guilib/GUIPanelContainer.h"
#include "guilib/GUIWrappingListContainer.h"
#include "guilib/GUIControlGroupList.h"
#include "guilib/GUIButtonControl.h"
#include "guilib/GUIRadioButtonControl.h"
#include "guilib/GUIImage.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUITextBox.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/GUIProcessingObservation.h"
#include "guilib/IGUIContainer.h"
#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoHelper.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "music/dialogs/GUIDialogMusicInfo.h"
#include "music/dialogs/GUIDialogSongInfo.h"
#include "music/tags/MusicInfoTag.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "video/VideoInfoTag.h"
#include "video/dialogs/GUIDialogVideoInfo.h"
#include "view/GUIViewState.h"
#include "windows/GUIMediaWindow.h"
#include "windows/GUIWindowHome.h"
#include "music/windows/GUIWindowMusicNav.h"
#include "music/windows/GUIWindowMusicPlaylist.h"
#include "music/windows/GUIWindowMusicPlaylistEditor.h"
#include "video/windows/GUIWindowVideoNav.h"
#include "video/windows/GUIWindowVideoPlaylist.h"
#include "pictures/GUIWindowPictures.h"
#include "favourites/GUIWindowFavourites.h"
#include "addons/gui/GUIWindowAddonBrowser.h"
#include "events/windows/GUIWindowEventLog.h"
#include "games/windows/GUIWindowGames.h"

#include <typeinfo>

using namespace KODI::GUILIB;
using namespace KODI::GUILIB::GUIINFO;

namespace
{
const CGUIControl* ResolveContainerConditionControl(int contextWindow, const CGUIInfo& info)
{
  if (info.GetData1())
  {
    CGUIWindow* window = GUIINFO::GetWindow(contextWindow);
    return window ? window->GetControl(info.GetData1()) : nullptr;
  }
  return GUIINFO::GetActiveContainer(0, contextWindow);
}
} // namespace

std::optional<bool> CGUIControlsGUIInfo::TryGetContainerUpdating(int contextWindow,
                                                                 const CGUIInfo& info) const
{
  if (info.GetInfo() != CONTAINER_ISUPDATING)
    return std::nullopt;
  const auto* control = ResolveContainerConditionControl(contextWindow, info);
  if (!control)
    return std::nullopt;
  // Only these concrete controls have the audited IsUpdating semantics.
  // Do not bypass custom GetCondition implementations or unanswered queries.
  const auto& type = typeid(*control);
  if (type != typeid(CGUIListContainer) && type != typeid(CGUIFixedListContainer) &&
      type != typeid(CGUIWrappingListContainer) && type != typeid(CGUIPanelContainer))
    return std::nullopt;
  return static_cast<const CGUIBaseContainer*>(control)->TryIsUpdating();
}

std::optional<bool> CGUIControlsGUIInfo::TryObserveIndexedContainerUpdating(
    int contextWindow, const CGUIInfo& info) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate() || !info.GetData1() ||
      info.GetInfo() != CONTAINER_ISUPDATING)
    return std::nullopt;
  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* window = manager.GetWindowForInformationObservation(contextWindow);
  const auto* control = window ? window->GetControl(info.GetData1()) : nullptr;
  if (!control || !window->HasUniqueIndexedControl(*control) ||
      ResolveContainerConditionControl(contextWindow, info) != control)
    return std::nullopt;
  const auto& type = typeid(*control);
  if (type != typeid(CGUIListContainer) && type != typeid(CGUIFixedListContainer) &&
      type != typeid(CGUIWrappingListContainer) && type != typeid(CGUIPanelContainer))
    return std::nullopt;
  return static_cast<const CGUIBaseContainer*>(control)->TryObserveUpdating();
}

void CGUIControlsGUIInfo::SetContainerMoving(int id, bool next, bool scrolling)
{
  // magnitude 2 indicates a scroll, sign indicates direction
  m_containerMoves[id] = (next ? 1 : -1) * (scrolling ? 2 : 1);
}

void CGUIControlsGUIInfo::ResetContainerMovingCache()
{
  m_containerMoves.clear();
}

bool CGUIControlsGUIInfo::CanObserveIndexedControlState(int contextWindow,
                                                       const CGUIInfo& info) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate() || !info.GetData1() ||
      (info.GetInfo() != CONTROL_IS_VISIBLE && info.GetInfo() != CONTROL_IS_ENABLED &&
       info.GetInfo() != CONTROL_HAS_FOCUS && info.GetInfo() != CONTROL_GROUP_HAS_FOCUS &&
       info.GetInfo() != CONTROL_GET_LABEL))
    return false;

  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* window = manager.GetWindowForInformationObservation(contextWindow);
  if (!window)
    return false;

  // This query compares the window's cached focus ID, not a particular
  // control's focus flag. When no cached ID exists, GetFocusedControlID()
  // recursively searches children, including potentially opaque controls.
  // Keep that fallback unqualified.
  if (info.GetInfo() == CONTROL_HAS_FOCUS)
    return window->HasPublishedCachedFocusID();

  const auto* control = window->GetControl(info.GetData1());
  if (!control)
    return (info.GetInfo() == CONTROL_IS_VISIBLE || info.GetInfo() == CONTROL_GET_LABEL) &&
           GUIINFO::GetWindow(contextWindow) == window &&
           (typeid(*window) == typeid(CGUIWindow) || typeid(*window) == typeid(CGUIWindowHome));
  if (!window->HasUniqueIndexedControl(*control))
    return false;

  if (info.GetInfo() == CONTROL_GROUP_HAS_FOCUS)
  {
    if (info.GetData1() == static_cast<uint32_t>(window->GetID()))
      return false;
    const auto* focusable = window->GetFirstFocusableControl(info.GetData1());
    if (focusable && focusable != control)
      return false;
    // A selected child ID and recursive focus are distinct producers.
    const auto& type = typeid(*control);
    if (info.GetData2())
      return type == typeid(CGUIControlGroup);
    return (type == typeid(CGUIControlGroup) || type == typeid(CGUIControlGroupList)) &&
           static_cast<const CGUIControlGroup*>(control)->HasPublishedFocusTree(*window);
  }

  if (info.GetInfo() == CONTROL_GET_LABEL)
    return !info.GetData2() && typeid(*control) == typeid(CGUILabelControl) &&
           static_cast<const CGUILabelControl*>(control)->HasPublishedDescriptionDependencies();

  // These concrete controls use the base visibility/enabled state and the
  // indexed semantic publication contract. Page controls and foreign derived
  // controls may compute visibility from independently changing state.
  const auto& type = typeid(*control);
  return type == typeid(CGUIControlGroup) || type == typeid(CGUIControlGroupList) ||
         type == typeid(CGUIButtonControl) || type == typeid(CGUIRadioButtonControl) ||
         type == typeid(CGUIImage) ||
         type == typeid(CGUILabelControl);
}

bool CGUIControlsGUIInfo::CanObserveIndexedContainerCursor(int contextWindow,
                                                          const CGUIInfo& info) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate() || !info.GetData1() ||
      (info.GetInfo() != CONTAINER_POSITION && info.GetInfo() != CONTAINER_ROW &&
       info.GetInfo() != CONTAINER_COLUMN))
    return false;

  // Require a published window route and unique indexed container. Do not
  // grant authority to focused-container lookup or media-window fallbacks.
  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* window = manager.GetWindowForInformationObservation(contextWindow);
  if (!window)
    return false;

  const auto* control = window->GetControl(info.GetData1());
  if (!control || !window->HasUniqueIndexedControl(*control))
    return false;

  // These list implementations inherit the cursor/orientation predicates
  // from CGUIBaseContainer. All cursor changes use its publishing setter.
  // Panel row/column depend on independently calculated layout geometry.
  const auto& type = typeid(*control);
  return type == typeid(CGUIListContainer) || type == typeid(CGUIFixedListContainer) ||
         type == typeid(CGUIWrappingListContainer);
}

bool CGUIControlsGUIInfo::CanObserveIndexedContainerGeometry(int contextWindow,
                                                             const CGUIInfo& info,
                                                             bool label) const
{
  const auto id = info.GetInfo();
  if (!GUIProcessingObservationScope::IsInformationCandidate() || !info.GetData1() ||
      (id != CONTAINER_NUM_PAGES && id != CONTAINER_CURRENT_PAGE &&
       id != CONTAINER_NUM_ALL_ITEMS && id != CONTAINER_NUM_ITEMS && id != CONTAINER_HAS_NEXT &&
       id != CONTAINER_HAS_PREVIOUS && id != CONTAINER_ROW && id != CONTAINER_COLUMN))
    return false;

  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* window = manager.GetWindowForInformationObservation(contextWindow);
  if (!window)
    return false;
  const auto* control = window->GetControl(info.GetData1());
  if (!control || !window->HasUniqueIndexedControl(*control))
    return false;

  // Wrapping lists mutate their render-copy topology independently of list
  // replacement. Foreign containers, group lists and text boxes have other
  // geometry producers. Do not certify those routes here.
  const auto& type = typeid(*control);
  if (type == typeid(CGUIControlGroupList))
    return label && id == CONTAINER_NUM_ITEMS && GUIINFO::GetWindow(contextWindow) == window &&
           static_cast<const CGUIControlGroupList*>(control)->HasPublishedFocusabilityTree(*window);
  const bool panel = type == typeid(CGUIPanelContainer);
  if (!panel && type != typeid(CGUIListContainer) && type != typeid(CGUIFixedListContainer))
    return false;

  switch (info.GetInfo())
  {
    case CONTAINER_NUM_PAGES:
    case CONTAINER_CURRENT_PAGE:
    case CONTAINER_NUM_ALL_ITEMS:
      return label;
    case CONTAINER_NUM_ITEMS:
      return label && GUIINFO::GetWindow(contextWindow) == window &&
             static_cast<const CGUIBaseContainer*>(control)->HasPublishedItemCount();
    case CONTAINER_HAS_NEXT:
    case CONTAINER_HAS_PREVIOUS:
      return !label;
    case CONTAINER_ROW:
    case CONTAINER_COLUMN:
      return panel;
    default:
      // Scrolling timers and mutable item predicates need separate authority.
      return false;
  }
}

bool CGUIControlsGUIInfo::CanObserveIndexedContainerScrolling(int contextWindow,
                                                              const CGUIInfo& info) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate() || !info.GetData1() ||
      info.GetInfo() != CONTAINER_SCROLLING)
    return false;

  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* window = manager.GetWindowForInformationObservation(contextWindow);
  if (!window)
    return false;
  const auto* control = window->GetControl(info.GetData1());
  if (!control || !window->HasUniqueIndexedControl(*control))
    return false;

  const auto& type = typeid(*control);
  if (type != typeid(CGUIListContainer) && type != typeid(CGUIFixedListContainer) &&
      type != typeid(CGUIWrappingListContainer) && type != typeid(CGUIPanelContainer))
    return false;

  // Both timer starts publish semantic work, so a stationary false result
  // cannot become time-dependent without invalidating the observation.
  return static_cast<const CGUIBaseContainer*>(control)->HasQuiescentScrollingInformation();
}

bool CGUIControlsGUIInfo::CanObserveImplicitFocusedContainerCondition(
    int contextWindow, const CGUIInfo& info) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate() || info.GetData1())
    return false;

  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* window = manager.GetWindowForInformationObservation(contextWindow);
  // The native base and Home windows inherit the fixed non-media route.
  // Other derived windows may select a view or change media classification.
  if (!window || (typeid(*window) != typeid(CGUIWindow) &&
                  typeid(*window) != typeid(CGUIWindowHome)) ||
      !window->HasPublishedCachedFocusID())
    return false;

  const int id = window->GetFocusedControlID();
  const auto* control = window->GetControl(id);
  if (!control || !window->HasUniqueIndexedControl(*control) || !control->IsContainer())
    return false;

  // Check the cached lookup itself is authoritative, rather than admitting a
  // recursive fallback that happens to return the same ID. Known concrete
  // containers publish focus loss through CGUIControl::SetFocus.
  const auto& type = typeid(*control);
  if (type != typeid(CGUIListContainer) && type != typeid(CGUIFixedListContainer) &&
      type != typeid(CGUIWrappingListContainer) && type != typeid(CGUIPanelContainer))
    return false;
  if (!control->HasFocus() || window->GetFocusedControl() != control)
    return false;

  const CGUIInfo indexed(info.GetInfo(), id, info.GetData2());
  return CanObserveIndexedContainerCursor(contextWindow, indexed) ||
         CanObserveIndexedContainerGeometry(contextWindow, indexed, false) ||
         CanObserveIndexedContainerScrolling(contextWindow, indexed);
}

bool CGUIControlsGUIInfo::CanObserveImplicitMediaView(int contextWindow,
                                                      const CGUIInfo& info,
                                                      bool label) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate() || info.GetData1() ||
      info.GetInfo() == CONTAINER_NUM_ITEMS)
    return false;

  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* window = manager.GetWindowForInformationObservation(contextWindow);
  if (!window)
    return false;

  // Only audited native implementations inherit the stable media-window
  // discriminator and the publishing view selection route. Foreign windows
  // can change their media classification independently of that route.
  const auto& type = typeid(*window);
  if (type != typeid(CGUIMediaWindow) && type != typeid(CGUIWindowVideoNav) &&
      type != typeid(CGUIWindowVideoPlaylist) && type != typeid(CGUIWindowMusicNav) &&
      type != typeid(CGUIWindowMusicPlayList) && type != typeid(CGUIWindowMusicPlaylistEditor) &&
      type != typeid(CGUIWindowPictures) && type != typeid(CGUIWindowFavourites) &&
      type != typeid(CGUIWindowAddonBrowser) && type != typeid(CGUIWindowEventLog) &&
      type != typeid(KODI::GAME::CGUIWindowGames))
    return false;

  // Labels use a media-filtered lookup while conditions use the unfiltered
  // window and its active container. Admit labels only when the qualified
  // unfiltered route is itself the media window. Do not certify a filtered
  // fallback through an intervening non-media context or modal dialog.
  auto* media = static_cast<CGUIMediaWindow*>(window);
  if (label && GUIINFO::GetMediaWindow(contextWindow) != media)
    return false;
  const int id = media->GetViewContainerID();
  if (id <= 0)
    return false;
  const auto* control = media->GetControl(id);
  if (!control || !control->IsContainer() || !media->HasUniqueIndexedControl(*control) ||
      !media->HasPublishedViewSelection(*control))
    return false;
  if (!label && ResolveContainerConditionControl(contextWindow, info) != control)
    return false;

  const CGUIInfo indexed(info.GetInfo(), id, info.GetData2());
  if (label)
    return (info.GetInfo() == CONTAINER_POSITION &&
            CanObserveIndexedContainerCursor(contextWindow, indexed)) ||
           CanObserveIndexedContainerGeometry(contextWindow, indexed, true);
  return CanObserveIndexedContainerCursor(contextWindow, indexed) ||
         CanObserveIndexedContainerGeometry(contextWindow, indexed, false) ||
         CanObserveIndexedContainerScrolling(contextWindow, indexed);
}

bool CGUIControlsGUIInfo::CanObserveAbsentMediaWindow(int contextWindow) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate())
    return false;
  const auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  // Media-filtered lookup tries explicit context, topmost modal and active
  // window, even when the unfiltered lookup already found a window. Do not
  // infer absence merely from the currently selected unfiltered window.
  if (manager.ObserveActiveModalDialog() != std::optional<bool>{false} ||
      manager.GetTopmostModalDialog() != WINDOW_INVALID)
    return false;
  const auto nativeOrAbsent = [&](int id)
  {
    const auto* window = manager.GetWindow(id);
    return !window || (window->GetID() == id &&
                       (typeid(*window) == typeid(CGUIWindow) ||
                        typeid(*window) == typeid(CGUIWindowHome)));
  };
  return nativeOrAbsent(contextWindow) && nativeOrAbsent(manager.GetActiveWindow()) &&
         GUIINFO::GetMediaWindow(contextWindow) == nullptr;
}

bool CGUIControlsGUIInfo::CanObserveAbsentContainerLabel(int contextWindow,
                                                         const CGUIInfo& info) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate() || info.GetData1() ||
      info.GetData2() || !info.GetData3().empty() ||
      (info.GetInfo() != CONTAINER_NUM_ITEMS && info.GetInfo() != CONTAINER_CURRENT_ITEM &&
       info.GetInfo() != CONTAINER_SORT_METHOD))
    return false;

  // Implicit labels use the media-window fallback chain. Only a published
  // absence of that exact route makes their empty result complete.
  return CanObserveAbsentMediaWindow(contextWindow);
}

bool CGUIControlsGUIInfo::CanObserveAbsentContainerContent(int contextWindow) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate())
    return false;
  const CGUIWindow* window = GUIINFO::GetWindow(contextWindow);
  if (window && (window->GetID() == WINDOW_DIALOG_MUSIC_INFO ||
                 window->GetID() == WINDOW_DIALOG_SONG_INFO ||
                 window->GetID() == WINDOW_DIALOG_VIDEO_INFO))
    return false;
  return GUIINFO::GetMediaWindow(contextWindow) == nullptr;
}

bool CGUIControlsGUIInfo::InitCurrentItem(CFileItem* item)
{
  return false;
}

bool CGUIControlsGUIInfo::GetLabel(std::string& value,
                                   const CFileItem* item,
                                   int contextWindow,
                                   const CGUIInfo& info,
                                   std::string* fallback) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // CONTAINER_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case CONTAINER_FOLDERPATH:
    case CONTAINER_FOLDERNAME:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        if (info.GetInfo() == CONTAINER_FOLDERNAME)
          value = window->CurrentDirectory().GetLabel();
        else
          value = CURL(window->CurrentDirectory().GetPath()).GetWithoutUserDetails();
        return true;
      }
      break;
    }
    case CONTAINER_PLUGINNAME:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        const CURL url(window->CurrentDirectory().GetPath());
        if (url.IsProtocol("plugin"))
        {
          value = URIUtils::GetFileName(url.GetHostName());
          return true;
        }
      }
      break;
    }
    case CONTAINER_VIEWCOUNT:
    case CONTAINER_VIEWMODE:
    {
      CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        const CGUIControl* control = window->GetControl(window->GetViewContainerID());
        if (control && control->IsContainer())
        {
          if (info.GetInfo() == CONTAINER_VIEWMODE)
          {
            value = static_cast<const IGUIContainer*>(control)->GetLabel();
            return true;
          }
          else if (info.GetInfo() == CONTAINER_VIEWCOUNT)
          {
            value = std::to_string(window->GetViewCount());
            return true;
          }
        }
      }
      break;
    }
    case CONTAINER_SORT_METHOD:
    case CONTAINER_SORT_ORDER:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        const CGUIViewState* viewState = window->GetViewState();
        if (viewState)
        {
          if (info.GetInfo() == CONTAINER_SORT_METHOD)
          {
            value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                viewState->GetSortMethodLabel());
            return true;
          }
          else if (info.GetInfo() == CONTAINER_SORT_ORDER)
          {
            value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                viewState->GetSortOrderLabel());
            return true;
          }
        }
      }
      break;
    }
    case CONTAINER_PROPERTY:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetProperty(info.GetData3()).asString();
        return true;
      }
      break;
    }
    case CONTAINER_ART:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetArt(info.GetData3());
        return true;
      }
      break;
    }
    case CONTAINER_CONTENT:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetContent();
        return true;
      }
      break;
    }
    case CONTAINER_SHOWPLOT:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetProperty("showplot").asString();
        return true;
      }
      break;
    }
    case CONTAINER_SHOWTITLE:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetProperty("showtitle").asString();
        return true;
      }
      break;
    }
    case CONTAINER_PLUGINCATEGORY:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetProperty("plugincategory").asString();
        return true;
      }
      break;
    }
    case CONTAINER_TOTALTIME:
    case CONTAINER_TOTALWATCHED:
    case CONTAINER_TOTALUNWATCHED:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        int count = 0;
        const CFileItemList& items = window->CurrentDirectory();
        for (const auto& i : items)
        {
          // Iterate through container and count watched, unwatched and total duration.
          if (info.GetInfo() == CONTAINER_TOTALWATCHED && i->HasVideoInfoTag() &&
              i->GetVideoInfoTag()->GetPlayCount() > 0)
            count += 1;
          else if (info.GetInfo() == CONTAINER_TOTALUNWATCHED && i->HasVideoInfoTag() &&
                   i->GetVideoInfoTag()->GetPlayCount() == 0)
            count += 1;
          else if (info.GetInfo() == CONTAINER_TOTALTIME && i->HasMusicInfoTag())
            count += i->GetMusicInfoTag()->GetDuration();
          else if (info.GetInfo() == CONTAINER_TOTALTIME && i->HasVideoInfoTag())
            count += i->GetVideoInfoTag()->m_streamDetails.GetVideoDuration();
        }
        if (info.GetInfo() == CONTAINER_TOTALTIME && count > 0)
        {
          value = StringUtils::SecondsToTimeString(count);
          return true;
        }
        else if (info.GetInfo() == CONTAINER_TOTALWATCHED ||
                 info.GetInfo() == CONTAINER_TOTALUNWATCHED)
        {
          value = std::to_string(count);
          return true;
        }
      }
      break;
    }
    case CONTAINER_NUM_PAGES:
    case CONTAINER_CURRENT_PAGE:
    case CONTAINER_NUM_ITEMS:
    case CONTAINER_POSITION:
    case CONTAINER_ROW:
    case CONTAINER_COLUMN:
    case CONTAINER_CURRENT_ITEM:
    case CONTAINER_NUM_ALL_ITEMS:
    case CONTAINER_NUM_NONFOLDER_ITEMS:
    {
      const CGUIControl* control = nullptr;
      if (info.GetData1())
      { // container specified
        CGUIWindow* window{GUIINFO::GetWindow(contextWindow)};
        if (window)
          control = window->GetControl(info.GetData1());
      }
      else
      { // no container specified - assume a mediawindow
        CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
        if (window)
          control = window->GetControl(window->GetViewContainerID());
      }
      if (control)
      {
        if (control->IsContainer())
          value = static_cast<const IGUIContainer*>(control)->GetLabel(info.GetInfo());
        else if (control->GetControlType() == CGUIControl::GUICONTROL_GROUPLIST)
          value = static_cast<const CGUIControlGroupList*>(control)->GetLabel(info.GetInfo());
        else if (control->GetControlType() == CGUIControl::GUICONTROL_TEXTBOX)
          value = static_cast<const CGUITextBox*>(control)->GetLabel(info.GetInfo());
        return true;
      }
      break;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // CONTROL_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case CONTROL_GET_LABEL:
    {
      CGUIWindow* window{GUIINFO::GetWindow(contextWindow)};
      if (window)
      {
        const CGUIControl* control = window->GetControl(info.GetData1());
        if (control)
        {
          int data2 = info.GetData2();
          if (data2)
            value = control->GetDescriptionByIndex(data2);
          else if (CanObserveIndexedControlState(contextWindow, info))
          {
            // A dynamic label owns no separate notification contract. Observe
            // every nested info read, including its fallback, and replay the
            // exact dependency witness into the containing expression.
            GUIInformationDependency dependency;
            {
              GUIProcessingObservationScope::InformationReadScope read(true);
              value = control->GetDescription();
              dependency = read.GetDependency();
            }
            GUIProcessingObservationScope::ReplayInformationDependency(dependency);
          }
          else
            value = control->GetDescription();
          return true;
        }
      }
      break;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // WINDOW_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case WINDOW_PROPERTY:
    {
      const CGUIWindow* window{nullptr};
      if (info.GetData1())
      { // window specified
        window = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(info.GetData1());
      }
      else
      { // no window specified - assume active
        window = GUIINFO::GetWindow(contextWindow);
      }
      if (window)
      {
        // An implicit property query can use the notified numeric context
        // only when the resolved window is that exact context, not a fallback.
        if (!info.GetData1() &&
            (contextWindow == 0 || contextWindow == WINDOW_INVALID ||
             window->GetID() != contextWindow))
          GUIProcessingObservationScope::ObserveUnnotifiedInformation();
        value = window->GetProperty(info.GetData3()).asString();
        return true;
      }
      break;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // SYSTEM_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case SYSTEM_CURRENT_WINDOW:
      value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
          CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindowOrDialog());
      return true;
    case SYSTEM_STARTUP_WINDOW:
      value = std::to_string(CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
          CSettings::SETTING_LOOKANDFEEL_STARTUPWINDOW));
      return true;
    case SYSTEM_CURRENT_CONTROL:
    case SYSTEM_CURRENT_CONTROL_ID:
    {
      const CGUIWindow* window{CServiceBroker::GetGUI()->GetWindowManager().GetWindow(
          CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindowOrDialog())};
      if (window)
      {
        CGUIControl* control = window->GetFocusedControl();
        if (control)
        {
          if (info.GetInfo() == SYSTEM_CURRENT_CONTROL_ID)
            value = std::to_string(control->GetID());
          else if (info.GetInfo() == SYSTEM_CURRENT_CONTROL)
            value = control->GetDescription();
          return true;
        }
      }
      break;
    }
    case SYSTEM_PROGRESS_BAR:
    {
      const CGUIDialogProgress* bar{
          CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(
              WINDOW_DIALOG_PROGRESS)};
      if (bar && bar->IsDialogRunning())
        value = std::to_string(bar->GetPercentage());
      return true;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // FANART_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case FANART_COLOR1:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetProperty("fanart_color1").asString();
        return true;
      }
      break;
    }
    case FANART_COLOR2:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetProperty("fanart_color2").asString();
        return true;
      }
      break;
    }
    case FANART_COLOR3:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetProperty("fanart_color3").asString();
        return true;
      }
      break;
    }
    case FANART_IMAGE:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetArt("fanart");
        return true;
      }
      break;
    }
    default:
      break;
  }

  return false;
}

bool CGUIControlsGUIInfo::GetInt(int& value,
                                 const CGUIListItem* gitem,
                                 int contextWindow,
                                 const CGUIInfo& info) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // SYSTEM_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case SYSTEM_PROGRESS_BAR:
    {
      const CGUIDialogProgress* bar{
          CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(
              WINDOW_DIALOG_PROGRESS)};
      if (bar && bar->IsDialogRunning())
        value = bar->GetPercentage();
      return true;
    }
    default:
      break;
  }

  return false;
}

bool CGUIControlsGUIInfo::GetBool(bool& value,
                                  const CGUIListItem* gitem,
                                  int contextWindow,
                                  const CGUIInfo& info) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // CONTAINER_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case CONTAINER_HASFILES:
    case CONTAINER_HASFOLDERS:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        const CFileItemList& items = window->CurrentDirectory();
        for (const auto& item : items)
        {
          if ((!item->IsFolder() && info.GetInfo() == CONTAINER_HASFILES) ||
              (item->IsFolder() && !item->IsParentFolder() &&
               info.GetInfo() == CONTAINER_HASFOLDERS))
          {
            value = true;
            return true;
          }
        }
      }
      break;
    }
    case CONTAINER_STACKED:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().GetProperty("isstacked").asBoolean();
        return true;
      }
      break;
    }
    case CONTAINER_HAS_THUMB:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CurrentDirectory().HasArt("thumb");
        return true;
      }
      break;
    }
    case CONTAINER_CAN_FILTER:
    {
      CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = !window->CanFilterAdvanced();
        return true;
      }
      break;
    }
    case CONTAINER_CAN_FILTERADVANCED:
    {
      CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->CanFilterAdvanced();
        return true;
      }
      break;
    }
    case CONTAINER_FILTERED:
    {
      CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        value = window->IsFiltered();
        return true;
      }
      break;
    }
    case CONTAINER_SORT_METHOD:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        const CGUIViewState* viewState = window->GetViewState();
        if (viewState)
        {
          value = (static_cast<int>(viewState->GetSortMethod().sortBy) == info.GetData2());
          return true;
        }
      }
      break;
    }
    case CONTAINER_SORT_DIRECTION:
    {
      const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
      if (window)
      {
        const CGUIViewState* viewState = window->GetViewState();
        if (viewState)
        {
          value = (static_cast<unsigned int>(viewState->GetSortOrder()) == info.GetData1());
          return true;
        }
      }
      break;
    }
    case CONTAINER_CONTENT:
    {
      std::string content;
      CGUIWindow* window{GUIINFO::GetWindow(contextWindow)};
      if (window)
      {
        if (window->GetID() == WINDOW_DIALOG_MUSIC_INFO)
          content = static_cast<CGUIDialogMusicInfo*>(window)->GetContent();
        else if (window->GetID() == WINDOW_DIALOG_SONG_INFO)
          content = static_cast<CGUIDialogSongInfo*>(window)->GetContent();
        else if (window->GetID() == WINDOW_DIALOG_VIDEO_INFO)
          content = static_cast<CGUIDialogVideoInfo*>(window)->CurrentDirectory().GetContent();
      }
      if (content.empty())
      {
        const CGUIMediaWindow* mediaWindow{GUIINFO::GetMediaWindow(contextWindow)};
        if (mediaWindow)
          content = mediaWindow->CurrentDirectory().GetContent();
      }
      value = StringUtils::EqualsNoCase(info.GetData3(), content);
      return true;
    }
    case CONTAINER_ROW:
    case CONTAINER_COLUMN:
    case CONTAINER_POSITION:
    case CONTAINER_HAS_NEXT:
    case CONTAINER_HAS_PREVIOUS:
    case CONTAINER_SCROLLING:
    case CONTAINER_SUBITEM:
    case CONTAINER_ISUPDATING:
    case CONTAINER_HAS_PARENT_ITEM:
    {
      if (const auto* control = ResolveContainerConditionControl(contextWindow, info))
      {
        value = control->GetCondition(info.GetInfo(), info.GetData2());
        return true;
      }
      break;
    }
    case CONTAINER_HAS_FOCUS:
    { // grab our container
      CGUIWindow* window{GUIINFO::GetWindow(contextWindow)};
      if (window)
      {
        const CGUIControl* control = window->GetControl(info.GetData1());
        if (control && control->IsContainer())
        {
          const CFileItemPtr item = std::static_pointer_cast<CFileItem>(
              static_cast<const IGUIContainer*>(control)->GetListItem(0));
          if (item &&
              item->GetProgramCount() ==
                  info.GetData2()) //! @todo remove hack to use programcount to store item id
          {
            value = true;
            return true;
          }
        }
      }
      break;
    }
    case CONTAINER_SCROLL_PREVIOUS:
    case CONTAINER_MOVE_PREVIOUS:
    case CONTAINER_MOVE_NEXT:
    case CONTAINER_SCROLL_NEXT:
    {
      int containerId = -1;
      if (info.GetData1())
      {
        containerId = info.GetData1();
      }
      else
      {
        // no parameters, so we assume it's just requested for a media window.  It therefore
        // can only happen if the list has focus.
        const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
        if (window)
          containerId = window->GetViewContainerID();
      }
      if (containerId != -1)
      {
        const std::map<int, int>::const_iterator it = m_containerMoves.find(containerId);
        if (it != m_containerMoves.end())
        {
          if (info.GetInfo() == CONTAINER_SCROLL_PREVIOUS)
            value = it->second <= -2;
          else if (info.GetInfo() == CONTAINER_MOVE_PREVIOUS)
            value = it->second <= -1;
          else if (info.GetInfo() == CONTAINER_MOVE_NEXT)
            value = it->second >= 1;
          else if (info.GetInfo() == CONTAINER_SCROLL_NEXT)
            value = it->second >= 2;
          return true;
        }
      }
      break;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // CONTROL_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case CONTROL_IS_VISIBLE:
    {
      CGUIWindow* window{GUIINFO::GetWindow(contextWindow)};
      if (window)
      {
        // Note: This'll only work for unique id's
        const CGUIControl* control = window->GetControl(info.GetData1());
        if (control)
        {
          value = control->IsVisible();
          return true;
        }
      }
      break;
    }
    case CONTROL_IS_ENABLED:
    {
      CGUIWindow* window{GUIINFO::GetWindow(contextWindow)};
      if (window)
      {
        // Note: This'll only work for unique id's
        const CGUIControl* control = window->GetControl(info.GetData1());
        if (control)
        {
          value = !control->IsDisabled();
          return true;
        }
      }
      break;
    }
    case CONTROL_HAS_FOCUS:
    {
      const CGUIWindow* window{GUIINFO::GetWindow(contextWindow)};
      if (window)
      {
        value = (window->GetFocusedControlID() == static_cast<int>(info.GetData1()));
        return true;
      }
      break;
    }
    case CONTROL_GROUP_HAS_FOCUS:
    {
      CGUIWindow* window{GUIINFO::GetWindow(contextWindow)};
      if (window)
      {
        value = window->ControlGroupHasFocus(info.GetData1(), info.GetData2());
        return true;
      }
      break;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // WINDOW_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case WINDOW_IS_MEDIA:
    { // note: This doesn't return true for dialogs (content, favourites, login, videoinfo)
      const CGUIWindowManager& windowMgr{CServiceBroker::GetGUI()->GetWindowManager()};
      const CGUIWindow* window{windowMgr.GetWindow(windowMgr.GetActiveWindow())};
      if (window)
      {
        value = window->IsMediaWindow();
        return true;
      }
      break;
    }
    case WINDOW_IS:
    {
      if (info.GetData1())
      {
        const CGUIWindowManager& windowMgr{CServiceBroker::GetGUI()->GetWindowManager()};
        const CGUIWindow* window{windowMgr.GetWindow(contextWindow)};
        if (!window)
        {
          // try topmost dialog
          window = windowMgr.GetWindow(windowMgr.GetTopmostModalDialog());
          if (!window)
          {
            // try active window
            window = windowMgr.GetWindow(windowMgr.GetActiveWindow());
          }
        }
        if (window)
        {
          value = (window && window->GetID() == static_cast<int>(info.GetData1()));
          return true;
        }
      }
      break;
    }
    case WINDOW_IS_VISIBLE:
    {
      if (info.GetData1() && GUIProcessingObservationScope::IsInformationCandidate())
      {
        bool qualified = false;
        value = CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(
            info.GetData1(), false, &qualified);
        if (!qualified)
          GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      }
      else if (info.GetData1())
        value = CServiceBroker::GetGUI()->GetWindowManager().IsWindowVisible(info.GetData1());
      else
        value = CServiceBroker::GetGUI()->GetWindowManager().IsWindowVisible(info.GetData3());
      return true;
    }
    case WINDOW_IS_ACTIVE:
    {
      if (info.GetData1() && GUIProcessingObservationScope::IsInformationCandidate())
      {
        bool qualified = false;
        value = CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(
            info.GetData1(), true, &qualified);
        if (!qualified)
          GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      }
      else if (info.GetData1())
        value = CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(info.GetData1());
      else if (GUIProcessingObservationScope::IsInformationCandidate() && !info.GetData3().empty())
      {
        bool qualified = false;
        value = CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(
            info.GetData3(), true, &qualified);
        if (!qualified)
          GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      }
      else
        value = CServiceBroker::GetGUI()->GetWindowManager().IsWindowActive(info.GetData3());
      return true;
    }
    case WINDOW_IS_DIALOG_TOPMOST:
    {
      if (info.GetData1())
        value = CServiceBroker::GetGUI()->GetWindowManager().IsDialogTopmost(info.GetData1());
      else
        value = CServiceBroker::GetGUI()->GetWindowManager().IsDialogTopmost(info.GetData3());
      return true;
    }
    case WINDOW_IS_MODAL_DIALOG_TOPMOST:
    {
      if (info.GetData1())
        value = CServiceBroker::GetGUI()->GetWindowManager().IsModalDialogTopmost(info.GetData1());
      else
        value = CServiceBroker::GetGUI()->GetWindowManager().IsModalDialogTopmost(info.GetData3());
      return true;
    }
    case WINDOW_NEXT:
    {
      if (info.GetData1())
      {
        value = (static_cast<int>(info.GetData1()) == m_nextWindowID);
        return true;
      }
      else
      {
        const CGUIWindow* window{
            CServiceBroker::GetGUI()->GetWindowManager().GetWindow(m_nextWindowID)};
        if (window &&
            StringUtils::EqualsNoCase(
                URIUtils::GetFileName(window->GetProperty("xmlfile").asString()), info.GetData3()))
        {
          value = true;
          return true;
        }
      }
      break;
    }
    case WINDOW_PREVIOUS:
    {
      if (info.GetData1())
      {
        value = (static_cast<int>(info.GetData1()) == m_prevWindowID);
        return true;
      }
      else
      {
        const CGUIWindow* window{
            CServiceBroker::GetGUI()->GetWindowManager().GetWindow(m_prevWindowID)};
        if (window &&
            StringUtils::EqualsNoCase(
                URIUtils::GetFileName(window->GetProperty("xmlfile").asString()), info.GetData3()))
        {
          value = true;
          return true;
        }
      }
      break;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // SYSTEM_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case SYSTEM_HAS_ACTIVE_MODAL_DIALOG:
    {
      const auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
      value = windows.HasModalDialog(true);
      if (GUIProcessingObservationScope::IsInformationCandidate())
      {
        // The existing window-condition publication covers registration, removal,
        // modality and the effective close-animation state. Keep the ordinary
        // query result; a missing or mismatched witness cannot authorize sleep.
        const auto published = windows.ObserveActiveModalDialog();
        if (!published || *published != value)
          GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      }
      return true;
    }
    case SYSTEM_HAS_VISIBLE_MODAL_DIALOG:
      value = CServiceBroker::GetGUI()->GetWindowManager().HasVisibleModalDialog();
      return true;
    case SYSTEM_HAS_INPUT_HIDDEN:
    {
      const CGUIDialogNumeric* pNumeric{
          CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogNumeric>(
              WINDOW_DIALOG_NUMERIC)};
      const CGUIDialogKeyboardGeneric* pKeyboard{
          CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogKeyboardGeneric>(
              WINDOW_DIALOG_KEYBOARD)};

      if (pNumeric && pNumeric->IsActive())
        value = pNumeric->IsInputHidden();
      else if (pKeyboard && pKeyboard->IsActive())
        value = pKeyboard->IsInputHidden();
      return true;
    }
    default:
      break;
  }

  return false;
}
