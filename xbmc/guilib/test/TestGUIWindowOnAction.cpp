/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "addons/Repository.h"
#include "addons/addoninfo/AddonInfoBuilder.h"
#include "GUILargeTextureManager.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "application/ApplicationRenderWaitPolicy.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "application/ApplicationStackHelper.h"
#include "ServiceManager.h"
#include "addons/AddonManager.h"
#include "commons/ilog.h"
#include "dialogs/GUIDialogPlayerProcessInfo.h"
#include "dialogs/GUIDialogBusyNoCancel.h"
#include "dialogs/GUIDialogMediaFilter.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "dialogs/GUIDialogSeekBar.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/SpecialProtocol.h"
#include "filesystem/VirtualDirectory.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIAudioManager.h"
#include "guilib/GUIControl.h"
#include "guilib/GUIBaseContainer.h"
#include "guilib/GUIListContainer.h"
#include "guilib/GUIFixedListContainer.h"
#include "guilib/GUIPanelContainer.h"
#include "guilib/GUIWrappingListContainer.h"
#include "guilib/listproviders/IListProvider.h"
#include "guilib/listproviders/StaticProvider.h"
#include "guilib/GUIStaticItem.h"
#include "guilib/GUIControlGroup.h"
#include "guilib/GUIControlGroupList.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUIDialog.h"
#include "guilib/GUIFont.h"
#include "guilib/GUIMultiImage.h"
#include "guilib/GUIProcessingObservation.h"
#include "guilib/GUIRadioButtonControl.h"
#include "guilib/GUITexture.h"
#include "guilib/guiinfo/GUIInfoProvider.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "playlists/SmartPlayList.h"
#include "pvr/guilib/guiinfo/PVRGUIInfo.h"
#include "pvr/addons/PVRClient.h"
#include "peripherals/Peripherals.h"
#include "profiles/ProfileManager.h"
#include "guilib/GUITexture.h"
#include "guilib/Texture.h"
#include "guilib/IDirtyRegionSolver.h"
#include "guilib/IWindowManagerCallback.h"
#include "GUIInfoManager.h"
#include "GUIUserMessages.h"
#include "guilib/GUIWindow.h"
#include "guilib/WindowIDs.h"
#include "weather/WeatherManager.h"
#include "games/controllers/ControllerManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/InputManager.h"
#include "interfaces/AnnouncementManager.h"
#include "interfaces/json-rpc/SettingsOperations.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/IMessageTarget.h"
#include "rendering/RenderSystem.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/SettingControl.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/dialogs/GUIDialogSettingsBase.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "cores/VideoPlayer/VideoPlayer.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "input/mouse/MouseStat.h"
#include "settings/SettingsComponent.h"
#include "settings/Settings.h"
#include "settings/lib/SettingsManager.h"
#include "settings/lib/SettingSection.h"
#include "storage/DetectDVDType.h"
#include "storage/MediaManager.h"
#include "guilib/GUIWindowManager.h"
#include "resources/ResourcesComponent.h"
#include "threads/Thread.h"
#include "threads/Event.h"
#include "video/windows/GUIWindowFullScreen.h"
#include "video/windows/GUIWindowVideoNav.h"
#include "windowing/WinSystem.h"
#include "windows/GUIWindowFileManager.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML.h"
#include "utils/XBMCTinyXML2.h"
#include "utils/TimeFormat.h"
#include "utils/GpuTelemetryStore.h"
#include "utils/AlarmClock.h"
#include "utils/ResourceTelemetry.h"
#include "video/VideoInfoTag.h"
#include "windows/GUIMediaWindow.h"
#include "windows/GUIWindowHome.h"
#include "windows/GUIWindowPointer.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

namespace ADDON
{
struct CAddonMgrGuiDependencyTestAccess
{
  static void Replace(CAddonMgr& manager, AddonInfoMap installed,
                      std::map<std::string, AddonDisabledReason, std::less<>> disabled)
  {
    std::unique_lock lock(manager.m_critSection);
    manager.ReplaceAddonMembership(std::move(installed), std::move(disabled));
  }
};
} // namespace ADDON

namespace
{

constexpr int WINDOW_ID = 5000;
constexpr int GROUP_ID = 5001;
constexpr int CHILD_ID = 5002;
constexpr int DEFAULT_CONTROL_ID = 5003;

class CTestRenderSystem : public CRenderSystemBase
{
public:
  RenderBackend backend{RenderBackend::UNKNOWN};
  RenderBackend GetRenderBackend() const override { return backend; }
  bool InitRenderSystem() override { return true; }
  bool DestroyRenderSystem() override { return true; }
  bool ResetRenderSystem(int width, int height) override { return true; }
  bool BeginRender() override { return true; }
  bool EndRender() override { return true; }
  void PresentRender(bool rendered, bool videoLayer) override {}
  bool ClearBuffers(KODI::UTILS::COLOR::Color color) override { return true; }
  bool IsExtSupported(const char* extension) const override { return false; }
  void SetViewPort(const CRect& viewPort) override {}
  void GetViewPort(CRect& viewPort) override {}
  void SetScissors(const CRect& rect) override {}
  void ResetScissors() override {}
  void CaptureStateBlock() override {}
  void ApplyStateBlock() override {}
  void SetCameraPosition(const CPoint& camera,
                         int screenWidth,
                         int screenHeight,
                         float stereoFactor) override
  {
  }
};

class CTestWinSystem : public CWinSystemBase
{
public:
  DisplayCapabilityQuery QueryDisplayCapabilities() const override
  {
    return {DisplayCapabilityQueryStatus::UNSUPPORTED};
  }

  CRenderSystemBase* GetRenderSystem() override { return &m_renderSystem; }
  bool CreateNewWindow(const std::string& name, bool fullScreen, RESOLUTION_INFO& res) override
  {
    return true;
  }
  bool ResizeWindow(int newWidth, int newHeight, int newLeft, int newTop) override { return true; }
  bool SetFullScreen(bool fullScreen, RESOLUTION_INFO& res, bool blankOtherDisplays) override
  {
    return true;
  }
  void Register(IDispResource* resource) override {}
  void Unregister(IDispResource* resource) override {}

private:
  CTestRenderSystem m_renderSystem;
};

class CScopedWinSystemRegistration
{
public:
  explicit CScopedWinSystemRegistration(CWinSystemBase& winSystem)
    : m_previousWinSystem(CServiceBroker::GetWinSystem())
  {
    CServiceBroker::RegisterWinSystem(&winSystem);
  }

  ~CScopedWinSystemRegistration()
  {
    if (m_previousWinSystem)
      CServiceBroker::RegisterWinSystem(m_previousWinSystem);
    else
      CServiceBroker::UnregisterWinSystem();
  }

private:
  CWinSystemBase* m_previousWinSystem;
};

class CTestGUIComponent : public CGUIComponent
{
public:
  CTestGUIComponent() : CGUIComponent(false)
  {
    m_pWindowManager = std::make_unique<CGUIWindowManager>();
    m_guiInfoManager = std::make_unique<CGUIInfoManager>();
    m_guiAudioManager = std::make_unique<CGUIAudioManager>();
    CServiceBroker::RegisterGUI(this);
  }

  ~CTestGUIComponent() override
  {
    if (m_pWindowManager)
    {
      m_pWindowManager->DeInitialize();
      m_pWindowManager.reset();
    }
  }
};

class CScopedGUIRegistration
{
public:
  CScopedGUIRegistration() : m_previous(CServiceBroker::GetGUI()) {}

  ~CScopedGUIRegistration()
  {
    if (m_previous)
      CServiceBroker::RegisterGUI(m_previous);
    else
      CServiceBroker::UnregisterGUI();
  }

private:
  CGUIComponent* m_previous;
};

class CScopedAppMessengerRegistration
{
public:
  CScopedAppMessengerRegistration()
    : m_previous(CServiceBroker::GetAppMessenger()),
      m_messenger(std::make_shared<KODI::MESSAGING::CApplicationMessenger>())
  {
    m_messenger->SetProcessThread(CThread::GetCurrentThreadId());
    CServiceBroker::RegisterAppMessenger(m_messenger);
  }

  ~CScopedAppMessengerRegistration()
  {
    if (m_previous)
      CServiceBroker::RegisterAppMessenger(m_previous);
    else
      CServiceBroker::UnregisterAppMessenger();
  }

private:
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_previous;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_messenger;
};

class CScopedSettingsComponentRegistration
{
public:
  CScopedSettingsComponentRegistration()
    : m_previous(CServiceBroker::GetSettingsComponent()),
      m_settings(std::make_shared<CSettingsComponent>())
  {
    CServiceBroker::RegisterSettingsComponent(m_settings);
  }

  ~CScopedSettingsComponentRegistration()
  {
    if (m_previous)
      CServiceBroker::RegisterSettingsComponent(m_previous);
    else
      CServiceBroker::UnregisterSettingsComponent();
  }

private:
  std::shared_ptr<CSettingsComponent> m_previous;
  std::shared_ptr<CSettingsComponent> m_settings;
};

class CTestAnimatedWindow : public CGUIWindow
{
public:
  explicit CTestAnimatedWindow(int id, bool supportsRetention = false)
    : CGUIWindow(id, ""), m_supportsRetention(supportsRetention)
  {
  }
  bool SupportsGuiOnlyRetention() const override { return m_supportsRetention; }

  bool HasAnimation(ANIMATION_TYPE type) override
  {
    return type == ANIM_TYPE_WINDOW_CLOSE || CGUIWindow::HasAnimation(type);
  }

  void QueueAnimation(ANIMATION_TYPE type) override
  {
    if (type == ANIM_TYPE_WINDOW_CLOSE)
      ++m_closeAnimationStarts;
    else
      CGUIWindow::QueueAnimation(type);
  }

  void FrameMove() override { ++m_frameMoves; }
  bool NeedsFrameMoveDuringDeferredProcessing() const override { return m_requiresFrameMove; }
  void SetRequiresFrameMove(bool required) { m_requiresFrameMove = required; }
  bool OnAction(const CAction&) override
  {
    ++m_actions;
    return true;
  }
  int CloseAnimationStarts() const { return m_closeAnimationStarts; }
  int FrameMoves() const { return m_frameMoves; }
  int Actions() const { return m_actions; }
  int Initializations() const { return m_initializations; }
  bool Activated() const { return m_active; }

protected:
  void OnInitWindow() override
  {
    ++m_initializations;
    CGUIWindow::OnInitWindow();
  }

private:
  int m_closeAnimationStarts{};
  int m_frameMoves{};
  int m_actions{};
  int m_initializations{};
  bool m_supportsRetention{false};
  bool m_requiresFrameMove{true};
};

class CTestActionWindow : public CGUIWindow
{
public:
  explicit CTestActionWindow(int id) : CGUIWindow(id, "") {}
  bool OnAction(const CAction&) override
  {
    ++actions;
    return true;
  }
  int actions{0};
};

class CResourceRetirementWindow : public CGUIWindow
{
public:
  explicit CResourceRetirementWindow(int id) : CGUIWindow(id, "") {}

  bool OnMessage(CGUIMessage&) override
  {
    FreeResources(true);
    resourcesStillAvailableDuringCallback = m_windowLoaded;
    return true;
  }

  void SetLoaded() { m_windowLoaded = true; }
  bool IsLoaded() const { return m_windowLoaded; }

  bool resourcesStillAvailableDuringCallback{false};
};

class CNotifyTestWindow : public CGUIWindow
{
public:
  explicit CNotifyTestWindow(int id) : CGUIWindow(id, "") {}
  bool OnMessage(CGUIMessage& message) override
  {
    if (message.GetMessage() == GUI_MSG_NOTIFY_ALL)
    {
      ++notifyCount;
      if (onNotify)
        onNotify();
    }
    return false;
  }

  std::function<void()> onNotify;
  int notifyCount{0};
};

class CDispatchMutationWindow : public CGUIWindow
{
public:
  explicit CDispatchMutationWindow(int id) : CGUIWindow(id, "") {}
  bool OnMessage(CGUIMessage& message) override
  {
    if (message.GetMessage() == GUI_MSG_REFRESH_TIMER)
    {
      ++calls;
      if (onRefresh)
        onRefresh();
    }
    return false;
  }

  std::function<void()> onRefresh;
  int calls{0};
};

class CAliasNotifyTestWindow : public CNotifyTestWindow
{
public:
  CAliasNotifyTestWindow(int id, int alias) : CNotifyTestWindow(id) { m_idRange.push_back(alias); }
};

class CReplaceDestinationOnCloseWindow : public CTestAnimatedWindow
{
public:
  CReplaceDestinationOnCloseWindow(int id, CGUIWindowManager& manager, int targetId)
    : CTestAnimatedWindow(id), m_manager(manager), m_targetId(targetId)
  {
  }

  void OnDeinitWindow(int nextWindowID) override
  {
    ++deinitCalls;
    m_manager.Remove(m_targetId);
    auto* replacement = new CTestAnimatedWindow(m_targetId);
    m_manager.Add(replacement);
    CGUIWindow::OnDeinitWindow(nextWindowID);
  }

  int deinitCalls{0};

private:
  CGUIWindowManager& m_manager;
  int m_targetId;
};

class CActionTransitionDialog : public CGUIDialog
{
public:
  CActionTransitionDialog(CGUIWindowManager& manager, int destinationId)
    : CGUIDialog(WINDOW_DIALOG_FULLSCREEN_INFO, ""),
      m_manager(manager),
      m_destinationId(destinationId)
  {
  }

  bool OnAction(const CAction&) override
  {
    ++actions;
    m_manager.ForceActivateWindow(m_destinationId);
    return false;
  }
  int actions{0};

private:
  CGUIWindowManager& m_manager;
  int m_destinationId;
};

class CTestNestedRenderCallback : public IWindowManagerCallback
{
public:
  void Process() override { ++processCalls; }

  void FrameMove(bool processEvents, bool processGUI) override
  {
    ++frameMoveCalls;
    eventsRequested = processEvents;
    guiProcessingRequested = processGUI;
  }

  void Render() override
  {
    ++renderCalls;
    manager->AfterRender();
  }

  bool GetRenderGUI() const override { return true; }

  CGUIWindowManager* manager{};
  int processCalls{};
  int frameMoveCalls{};
  int renderCalls{};
  bool eventsRequested{};
  bool guiProcessingRequested{};
};

class CTestRunningDialog : public CGUIDialog
{
public:
  explicit CTestRunningDialog(int id) : CGUIDialog(id, "") {}

  bool IsDialogRunning() const override { return m_running; }
  void SetRunning(bool running) { m_running = running; }

  void RunNestedRenderPass(bool renderOnly)
  {
    CGUIDialog::ProcessRenderLoop(renderOnly);
  }

private:
  bool m_running{false};
};

/*! \brief A focusable control that runs a callback when it is handed an action.
 *
 * Never handles the action, so CGUIWindow::OnAction goes on to walk up the chain.
 */
class CCallbackControl : public CGUIControl
{
public:
  CCallbackControl(int parentId, int id, std::function<void()> onAction)
    : CGUIControl(parentId, id, 0.0f, 0.0f, 10.0f, 10.0f),
      m_onAction(std::move(onAction))
  {
  }

  CCallbackControl* Clone() const override { return new CCallbackControl(*this); }

  bool CanFocus() const override { return m_focusable; }
  void SetFocusable(bool focusable) { m_focusable = focusable; }

  bool OnAction(const CAction& action) override
  {
    if (m_onAction)
      m_onAction();
    return false;
  }

private:
  std::function<void()> m_onAction;
  bool m_focusable{true};
};

/*! \brief A group that records having been offered an action.
 *
 * The flag is held through a shared_ptr so the test can still read it after the group
 * has been destroyed.
 */
class CRecordingGroup : public CGUIControlGroup
{
public:
  CRecordingGroup(int parentId, int id, std::shared_ptr<bool> offered)
    : CGUIControlGroup(parentId, id, 0.0f, 0.0f, 10.0f, 10.0f),
      m_offered(std::move(offered))
  {
  }

  CRecordingGroup* Clone() const override { return new CRecordingGroup(*this); }

  bool OnAction(const CAction& action) override
  {
    *m_offered = true;
    return false;
  }

private:
  std::shared_ptr<bool> m_offered;
};

/*! \brief A window holding a group holding a focused control.
 *
 * The nesting matters: a control parented directly by the window ends the walk
 * immediately, so there has to be a group in between for there to be a parent to
 * walk up to.
 */
class CTestWindow : public CGUIWindow
{
public:
  CTestWindow(std::shared_ptr<bool> parentOffered, std::function<void()> onChildAction)
    : CGUIWindow(WINDOW_ID, "")
  {
    auto* group = new CRecordingGroup(WINDOW_ID, GROUP_ID, std::move(parentOffered));
    auto* child = new CCallbackControl(GROUP_ID, CHILD_ID, std::move(onChildAction));
    child->SetFocus(true);
    group->AddControl(child);
    AddControl(group);
  }
};

class CUnfocusableControl : public CGUIControl
{
public:
  CUnfocusableControl(int parentId, int id) : CGUIControl(parentId, id, 0.0f, 0.0f, 10.0f, 10.0f) {}

  CUnfocusableControl* Clone() const override { return new CUnfocusableControl(*this); }

  bool CanFocus() const override { return false; }
};

class CFocusRecoveryWindow : public CGUIWindow
{
public:
  CFocusRecoveryWindow() : CGUIWindow(WINDOW_ID, "")
  {
    SetDefaultControl(DEFAULT_CONTROL_ID, true);

    auto* control = new CUnfocusableControl(WINDOW_ID, CHILD_ID);
    control->SetFocus(true);
    AddControl(control);
  }

  bool OnMessage(CGUIMessage&) override
  {
    ++m_focusRequests;
    return true;
  }

  int GetFocusRequests() const { return m_focusRequests; }
  void MarkInitializedForTest() { m_active = true; }

private:
  int m_focusRequests{0};
};

class CEmptyParentMediaWindow : public CGUIMediaWindow
{
public:
  explicit CEmptyParentMediaWindow(int emptyParentCount) : CGUIMediaWindow(5102, "")
  {
    m_history.AddPath(GetRootPath());
    for (int i = 0; i < emptyParentCount; ++i)
      m_history.AddPath(DirectoryPath(i));
    m_vecItems->SetPath(DirectoryPath(emptyParentCount - 1));
  }

  bool NavigateToParent() { return GoParentFolder(); }
  int UpdateCount() const { return m_updateCount; }
  const std::string& CurrentPath() const { return m_vecItems->GetPath(); }

  std::string GetRootPath() override { return "plugin://plugin.video.redlight/"; }

protected:
  bool Update(const std::string& directory, bool) override
  {
    ++m_updateCount;
    m_vecItems->Clear();
    const std::string path = directory.empty() ? GetRootPath() : directory;
    m_vecItems->SetPath(path);
    if (path == GetRootPath())
      m_vecItems->Add(CFileItemPtr(new CFileItem("root item")));
    m_history.AddPath(path, m_strFilterPath);
    return true;
  }

private:
  static std::string DirectoryPath(int index)
  {
    return "plugin://plugin.video.redlight/test/" + std::to_string(index);
  }

  int m_updateCount{0};
};

class CPublicationTestMediaWindow : public CGUIMediaWindow
{
public:
  explicit CPublicationTestMediaWindow(int id) : CGUIMediaWindow(id, "") {}

  std::string GetRootPath() override { return "memory://root/"; }
  bool UpdatePath(const std::string& path) { return CGUIMediaWindow::Update(path); }
  void FilterForTest(const std::string& filter) { OnFilterItems(filter); }
  void DeinitForTest() { CGUIMediaWindow::OnDeinitWindow(WINDOW_INVALID); }
  std::string PublishedPath() const { return m_vecItems->GetPath(); }
  unsigned int CloseRequests() const { return m_closeRequests; }
  unsigned int Deinitializations() const { return m_deinitializations; }
  std::vector<std::string> PublishedLabels() const
  {
    std::vector<std::string> labels;
    for (const auto& item : *m_vecItems)
      labels.emplace_back(item->GetLabel());
    return labels;
  }

  std::function<bool(const std::string&, CFileItemList&)> fetch;
  std::vector<std::string> requestedPaths;

  bool GetDirectory(const std::string& path, CFileItemList& items) override
  {
    requestedPaths.emplace_back(path);
    return fetch ? fetch(path, items) : false;
  }

  void UpdateButtons() override {}
  void OnPrepareFileItems(CFileItemList&) override {}
  void OnCacheFileItems(CFileItemList&) override {}

protected:
  void OnWindowCloseRequested(int nextWindowID) override
  {
    ++m_closeRequests;
    CGUIMediaWindow::OnWindowCloseRequested(nextWindowID);
  }
  void OnDeinitWindow(int nextWindowID) override
  {
    ++m_deinitializations;
    CGUIMediaWindow::OnDeinitWindow(nextWindowID);
  }

private:
  unsigned int m_closeRequests{0};
  unsigned int m_deinitializations{0};
};

class CRawDirectoryTestMediaWindow : public CPublicationTestMediaWindow
{
public:
  explicit CRawDirectoryTestMediaWindow(int id) : CPublicationTestMediaWindow(id) {}

  bool GetDirectory(const std::string& path, CFileItemList& items) override
  {
    return CGUIMediaWindow::GetDirectory(path, items);
  }

  std::vector<std::string> finalizedPaths;

protected:
  bool RetrieveDirectoryItems(const std::string& path, CFileItemList& items) override
  {
    requestedPaths.emplace_back(path);
    return fetch ? fetch(path, items) : false;
  }

  bool FinalizeRetrievedDirectory(const std::string& path,
                                  CFileItemList& items,
                                  const std::string*) override
  {
    finalizedPaths.emplace_back(path);
    // Use a value-only marker to test the owner finalization boundary without a skin.
    items.SetLabel("finalized");
    return true;
  }
};

class CPlaybackReturnTestMediaWindow : public CPublicationTestMediaWindow
{
public:
  CPlaybackReturnTestMediaWindow() : CPublicationTestMediaWindow(WINDOW_VIDEO_NAV) {}
  // These tests drive real init/deinit messages without creating a skin or
  // invoking password/profile activation policy in the window manager.
  bool IsActive() const override { return m_active; }
  void LeaveForTest(int destination)
  {
    OnWindowCloseRequested(destination);
    CGUIMessage msg(GUI_MSG_WINDOW_DEINIT, 0, 0, destination);
    OnMessage(msg);
  }
  void ReturnForTest(int previous)
  {
    auto& info = CServiceBroker::GetGUI()->GetInfoManager().GetInfoProviders().GetGUIControlsInfoProvider();
    info.SetPreviousWindow(previous);
    CGUIMessage msg(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_INVALID, GetID());
    OnMessage(msg);
    info.SetPreviousWindow(WINDOW_INVALID);
  }
  int UnfilteredCount() const { return m_unfilteredItems->Size(); }
};

class CColdPluginTestMediaWindow : public CPlaybackReturnTestMediaWindow
{
public:
  void SetupShares() override
  {
    m_rootDir.AllowNonLocalSources(false);
    m_rootDir.SetSources({});
  }
};

class CControlledIndependentRefreshBackend : public XFILE::IDirectory
{
public:
  bool GetDirectory(const CURL& url, CFileItemList& items) override
  {
    ++calls;
    entered.Set();
    if (!finish.Wait(std::chrono::seconds(5)) || !succeed)
      return false;
    if (empty)
      return true;
    auto item = std::make_shared<CFileItem>("refreshed");
    item->SetPath(url.Get() + "refreshed");
    item->SetLabelPreformatted(true);
    items.Add(item);
    return true; // intentionally allow late success after cancellation
  }
  bool AllowAll() const override { return true; }
  XFILE::CacheType GetCacheType(const CURL&) const override { return XFILE::CacheType::ALWAYS; }
  void CancelDirectory() override { ++cancellations; }

  CEvent entered;
  CEvent finish{true};
  std::atomic_int calls{0};
  std::atomic_int cancellations{0};
  bool succeed{true};
  bool empty{false};
};

class CIndependentRefreshRequestSource : public XFILE::CVirtualDirectory
{
public:
  explicit CIndependentRefreshRequestSource(
      const std::shared_ptr<CControlledIndependentRefreshBackend>& backend)
  {
    AllowNonLocalSources(false);
    SetFlags(XFILE::DIR_FLAG_DEFAULTS);
    EXPECT_TRUE(PublishDirImpl(backend));
  }
};

class CIndependentRefreshTestMediaWindow : public CPlaybackReturnTestMediaWindow
{
public:
  CIndependentRefreshTestMediaWindow()
  {
    fetch = [](const std::string& requested, CFileItemList& items)
    {
      items.SetPath(requested);
      auto item = std::make_shared<CFileItem>("retained");
      item->SetPath(requested + "retained");
      item->SetLabelPreformatted(true);
      items.Add(item);
      return true;
    };
  }
  std::shared_ptr<CControlledIndependentRefreshBackend> backend =
      std::make_shared<CControlledIndependentRefreshBackend>();
  std::function<void()> TakeWork() { return std::move(m_work); }
  bool HasWork() const { return static_cast<bool>(m_work); }
  bool UseFileDirectories() override { return false; }
  int finalizations{0};
  std::string FilterPathForTest() const { return m_strFilterPath; }

protected:
  std::unique_ptr<XFILE::CVirtualDirectory> CreateIndependentPluginRequest(const CURL&) override
  {
    return std::make_unique<CIndependentRefreshRequestSource>(backend);
  }
  bool QueueDirectoryPreparation(std::function<void()> work) override
  {
    EXPECT_FALSE(m_work);
    m_work = std::move(work);
    return true;
  }
  bool FinalizeRetrievedDirectory(const std::string&, CFileItemList&, const std::string*) override
  {
    ++finalizations;
    return true;
  }

private:
  std::function<void()> m_work;
};

class CForegroundDirectoryTestMediaWindow : public CPublicationTestMediaWindow
{
public:
  explicit CForegroundDirectoryTestMediaWindow(int id = 5161) : CPublicationTestMediaWindow(id)
  {
    m_backgroundLoad = true;
  }

  std::shared_ptr<CControlledIndependentRefreshBackend> backend =
      std::make_shared<CControlledIndependentRefreshBackend>();
  std::function<bool(CEvent&)> wait;
  std::function<void()> TakeWork() { return std::move(m_work); }
  std::unique_ptr<CFileItemList> Fetch(const std::string& path, bool& cancelled)
  {
    return GetDirectoryItems(CURL(path), false, &cancelled);
  }

protected:
  std::unique_ptr<XFILE::CVirtualDirectory> CreateForegroundDirectoryRequest() override
  {
    return std::make_unique<CIndependentRefreshRequestSource>(backend);
  }
  bool QueueDirectoryPreparation(std::function<void()> work) override
  {
    EXPECT_FALSE(m_work);
    m_work = std::move(work);
    return true;
  }
  bool WaitForForegroundDirectoryPreparation(CEvent& completed) override
  {
    return wait(completed);
  }

private:
  std::function<void()> m_work;
};

class CAsyncColdForegroundTestMediaWindow : public CIndependentRefreshTestMediaWindow
{
public:
  std::shared_ptr<CControlledIndependentRefreshBackend> rootBackend =
      std::make_shared<CControlledIndependentRefreshBackend>();
  void SetupShares() override
  {
    m_rootDir.AllowNonLocalSources(false);
    m_rootDir.SetSources({});
  }

protected:
  std::unique_ptr<XFILE::CVirtualDirectory> CreateForegroundNavigationRequest(const CURL& url) override
  {
    return std::make_unique<CIndependentRefreshRequestSource>(
        url.Get() == GetRootPath() ? rootBackend : backend);
  }
  bool BeginForegroundNavigationProgress(const std::shared_ptr<CGUIListItem>&,
                                         std::function<void()>) override
  {
    return true;
  }
  void EndForegroundNavigationProgress(const std::shared_ptr<CGUIListItem>&) override {}
};

class CAsyncColdRootSharesTestMediaWindow : public CAsyncColdForegroundTestMediaWindow
{
public:
  std::string GetRootPath() override { return ""; }
  void SetupShares() override
  {
    CMediaSource source;
    source.strPath = "plugin://test.async.failure.actual-root/";
    source.strName = "recovery root source";
    m_rootDir.AllowNonLocalSources(false);
    m_rootDir.SetSources({source});
  }

protected:
  std::unique_ptr<XFILE::CVirtualDirectory> CreateForegroundNavigationRequest(const CURL& url) override
  {
    if (url.Get().empty())
      return m_rootDir.CreateRequest();
    return CAsyncColdForegroundTestMediaWindow::CreateForegroundNavigationRequest(url);
  }
};

class CAsyncForegroundTestMediaWindow : public CForegroundDirectoryTestMediaWindow
{
public:
  explicit CAsyncForegroundTestMediaWindow(int id = 5161) : CForegroundDirectoryTestMediaWindow(id)
  {
    m_active = true;
    fetch = [](const std::string& path, CFileItemList& items)
    {
      items.SetPath(path);
      auto item = std::make_shared<CFileItem>("original");
      item->SetPath(path + "original");
      item->SetLabelPreformatted(true);
      items.Add(item);
      return true;
    };
  }
  bool Admit(const std::string& path) { return BeginForegroundNavigation(path, true, false); }
  bool NavigateParent() { return GoParentFolder(); }
  std::string HistoryAt(std::size_t skip = 0) const { return m_history.GetParentPathAfter(skip); }
  std::string FilterPath() const { return m_strFilterPath; }
  void SetFilterPathForTest(const std::string& path) { m_strFilterPath = path; }
  void SetParentHistory(const std::string& grandparent,
                        const std::string& parent,
                        const std::string& parentFilter,
                        const std::string& child)
  {
    m_history.ClearPathHistory();
    m_history.AddPath(GetRootPath());
    m_history.AddPath(grandparent);
    m_history.AddPath(parent, parentFilter);
    m_history.AddPath("special://test/node.xml/");
    m_history.AddPath(child.substr(0, child.size() - 1));
    m_history.AddPath(child, child);
    m_strFilterPath = child;
  }
  std::string finalizedParentItemPath;
  std::string emptyPublishedPath;
  bool finalizeSuccess{true};
  void CancelProgress()
  {
    auto callback = std::move(cancel);
    cancel = {};
    if (callback)
      callback();
  }
  int finalizations{0};
  int publications{0};
  std::function<void()> cancel;

protected:
  bool IsActive() const override { return m_active; }
  bool UseFileDirectories() override { return false; }
  std::unique_ptr<XFILE::CVirtualDirectory> CreateForegroundNavigationRequest(const CURL&) override
  {
    return CreateForegroundDirectoryRequest();
  }
  bool BeginForegroundNavigationProgress(const std::shared_ptr<CGUIListItem>&,
                                         std::function<void()> callback) override
  {
    cancel = std::move(callback);
    return true;
  }
  void EndForegroundNavigationProgress(const std::shared_ptr<CGUIListItem>&) override
  {
    cancel = {};
  }
  bool FinalizeRetrievedDirectory(const std::string&,
                                  CFileItemList&,
                                  const std::string* parentItemPath) override
  {
    ++finalizations;
    finalizedParentItemPath = parentItemPath ? *parentItemPath : "";
    return finalizeSuccess;
  }
  void AfterIndependentDirectoryPublication() override
  {
    ++publications;
    // Exercise the existing empty-publication rule independently of the skin's
    // fallback parent item, which ordinarily makes an empty view focusable.
    if (!emptyPublishedPath.empty() && m_vecItems->GetPath() == emptyPublishedPath)
      m_vecItems->ClearItems();
  }
};

class CAdvancedFilterTestMediaWindow : public CAsyncForegroundTestMediaWindow
{
public:
  explicit CAdvancedFilterTestMediaWindow(int id) : CAsyncForegroundTestMediaWindow(id)
  {
    fetch = [](const std::string& path, CFileItemList& items)
    {
      items.SetPath(path);
      items.SetContent("movies");
      for (const auto* label : {"original", "second"})
      {
        auto item = std::make_shared<CFileItem>(label);
        item->SetPath(path + label);
        item->SetLabelPreformatted(true);
        items.Add(item);
      }
      return true;
    };
  }

  struct QueryState
  {
    std::vector<unsigned int> calls;
    bool success{true};
    bool empty{false};
    std::function<void()> duringQuery;
  };
  std::shared_ptr<QueryState> queries = std::make_shared<QueryState>();
  bool queueSuccess{true};
  unsigned int PublishedFilter() const { return m_filter.GetLimit(); }
  static std::string InheritedPath(const std::string& path, unsigned int number)
  {
    KODI::PLAYLIST::CSmartPlaylist filter;
    if (!filter.LoadFromJson(R"({"type":"movies","rules":{"and":[{"field":"title","operator":"contains","value":["example"]}]}})"))
      return {};
    filter.SetLimit(number);
    std::string json;
    if (!filter.SaveAsJson(json))
      return {};
    CURL url(path);
    url.SetOption("filter", json);
    return url.Get();
  }
  std::vector<std::string> UnfilteredLabels() const
  {
    std::vector<std::string> labels;
    for (const auto& item : *m_unfilteredItems)
      labels.emplace_back(item->GetLabel());
    return labels;
  }
  bool Edit(unsigned int number)
  {
    KODI::PLAYLIST::CSmartPlaylist draft;
    if (number != 0 &&
        !draft.LoadFromJson(R"({"type":"movies","rules":{"and":[{"field":"title","operator":"contains","value":["example"]}]}})"))
      return false;
    draft.SetType("movies");
    draft.SetLimit(number);
    std::string json;
    return draft.SaveAsJson(json) && BeginAdvancedFilterPreparation(json);
  }

protected:
  bool CheckFilterAdvanced(const CFileItemList&, const std::string&) const override { return true; }
  bool CanContainFilter(const std::string& path) const override
  {
    return CURL(path).IsProtocol("videodb");
  }
  AdvancedFilterQuery CreateAdvancedFilterQuery() override
  {
    auto state = queries;
    return [state](const KODI::PLAYLIST::CSmartPlaylist& filter, CFileItemList& result,
                   const std::string& path)
    {
      state->calls.push_back(filter.GetLimit());
      if (auto callback = std::move(state->duringQuery))
        callback();
      const auto base = CURL(path).GetWithoutOptions();
      result.SetPath(base);
      result.SetProperty("path.db", filter.IsEmpty()
                                        ? base
                                        : base + "?filter=" + std::to_string(filter.GetLimit()));
      if (!state->empty)
      {
        const auto add = [&](const std::string& label)
        {
          auto item = std::make_shared<CFileItem>("matched");
          item->SetPath(base + label);
          result.Add(item);
        };
        if (filter.IsEmpty() || filter.GetLimit() == 1)
          add("original");
        if (filter.IsEmpty() || filter.GetLimit() != 1)
          add("second");
      }
      // Failed queries deliberately return partial data as well.
      return state->success;
    };
  }
  bool QueueDirectoryPreparation(std::function<void()> work) override
  {
    return queueSuccess && CForegroundDirectoryTestMediaWindow::QueueDirectoryPreparation(
                               std::move(work));
  }
};

// The actual foreground lifecycle, with a deterministic directory backend and
// query. Worker execution is explicitly separated from owner message dispatch.
class CInheritedFilterContinuationTestWindow : public CAdvancedFilterTestMediaWindow
{
public:
  CInheritedFilterContinuationTestWindow() : CAdvancedFilterTestMediaWindow(5161) {}
  std::string metadataFilter;
  std::string finalizedPath;
  std::vector<std::string> selections;
  std::vector<std::string> acceptedPaths;
  bool AdmitFolder(const std::string& path)
  {
    CFileItem folder(path, true);
    return BeginForegroundNavigation(path, true, false, &folder);
  }
  bool AdmitSearch(const std::string& path, const CFileItem& result)
  {
    return BeginForegroundSearchResult(path, result, false);
  }
  std::string HistoryFilterAt(std::size_t skip = 0) const
  {
    return m_history.GetParentPathAfter(skip, "", true);
  }

protected:
  bool FinalizeRetrievedDirectory(const std::string& path,
                                  CFileItemList& items,
                                  const std::string* parentItemPath) override
  {
    finalizedPath = path;
    if (!CAsyncForegroundTestMediaWindow::FinalizeRetrievedDirectory(path, items, parentItemPath))
      return false;
    items.ClearItems();
    if (!fetch(path, items))
      return false;
    if (!metadataFilter.empty())
      items.SetProperty("path.db", metadataFilter);
    return true;
  }
  void ApplyAcceptedDirectoryState(const CFileItemList& items) override
  {
    acceptedPaths.emplace_back(items.GetPath());
  }
  void SelectPublishedSearchResult(const CFileItem& result) override
  {
    selections.emplace_back(result.GetPath());
  }
};

class CHistoryResetTestMediaWindow : public CAsyncForegroundTestMediaWindow
{
public:
  explicit CHistoryResetTestMediaWindow(int id = 5161) : CAsyncForegroundTestMediaWindow(id) {}
  const std::string rootPath{"plugin://test.async.history.reset/"};
  void SetupShares() override
  {
    CMediaSource source;
    source.strPath = rootPath;
    source.strName = "history reset root";
    m_rootDir.AllowNonLocalSources(false);
    m_rootDir.SetSources({source});
  }
};

class CSearchResultTestMediaWindow : public CHistoryResetTestMediaWindow
{
public:
  explicit CSearchResultTestMediaWindow(int id = 5161) : CHistoryResetTestMediaWindow(id) {}
  void ExecuteContextAction(const std::string& action) { ExecutePluginContextMenuAction(action); }
  bool BackgroundLoadForTest() const { return m_backgroundLoad; }
  bool AdmitSearch(const std::string& path, const CFileItem& result, bool resetHistory)
  {
    return BeginForegroundSearchResult(path, result, resetHistory);
  }
  std::vector<std::string> selections;
  std::vector<std::string> selectionListings;
  bool supersedeSelection{false};

protected:
  void SelectPublishedSearchResult(const CFileItem& result) override
  {
    selections.emplace_back(result.GetPath());
    selectionListings.emplace_back(PublishedPath());
  }
  void AfterIndependentDirectoryPublication() override
  {
    CAsyncForegroundTestMediaWindow::AfterIndependentDirectoryPublication();
    if (supersedeSelection)
      FilterForTest("refreshed");
  }
};

class CSeasonContinuationTestMediaWindow : public CSearchResultTestMediaWindow
{
public:
  std::string seasonPath;
  std::string episodePath;
  bool repeatContinuation{false};
  bool rejectContinuationQueue{false};
  std::shared_ptr<CGUIListItem> progressToken;
  std::vector<std::string> finalizedPaths;
  bool AdmitSeason()
  {
    CFileItem folder(seasonPath, true);
    return BeginForegroundNavigation(seasonPath, true, false, &folder);
  }

protected:
  bool BeginForegroundNavigationProgress(const std::shared_ptr<CGUIListItem>& token,
                                         std::function<void()> callback) override
  {
    progressToken = token;
    return CSearchResultTestMediaWindow::BeginForegroundNavigationProgress(token,
                                                                          std::move(callback));
  }
  bool CanPrepareSeasonNavigation(const std::string& path) const override
  {
    return path == seasonPath;
  }
  std::optional<std::string> GetDirectoryContinuation(const CFileItemList& items) override
  {
    if (items.GetPath() == seasonPath || (repeatContinuation && items.GetPath() == episodePath))
      return episodePath;
    return std::nullopt;
  }
  bool QueueDirectoryPreparation(std::function<void()> work) override
  {
    if (rejectContinuationQueue)
      return false;
    return CSearchResultTestMediaWindow::QueueDirectoryPreparation(std::move(work));
  }
  bool FinalizeRetrievedDirectory(const std::string& path,
                                  CFileItemList& items,
                                  const std::string* parentItemPath) override
  {
    finalizedPaths.emplace_back(path);
    return CSearchResultTestMediaWindow::FinalizeRetrievedDirectory(path, items, parentItemPath);
  }
};

class CSeasonFlatteningTestPolicy : public CGUIWindowVideoNav
{
public:
  using CGUIWindowVideoNav::SeasonFlatteningPath;
};

class CLegacySeasonContinuationTestWindow : public CRawDirectoryTestMediaWindow
{
public:
  CLegacySeasonContinuationTestWindow() : CRawDirectoryTestMediaWindow(5161) {}
  const std::string seasonPath{"videodb://tvshows/titles/987654399/"};
  const std::string episodePath{seasonPath + "-2/"};

protected:
  std::optional<std::string> GetDirectoryContinuation(const CFileItemList& items) override
  {
    if (items.GetPath() == seasonPath)
      return episodePath;
    return std::nullopt;
  }
};

class CContextMenuBuiltinTestReceiver : public KODI::MESSAGING::IMessageTarget
{
public:
  int GetMessageMask() override { return TMSG_MASK_APPLICATION; }
  void OnApplicationMessage(KODI::MESSAGING::ThreadMessage* message) override
  {
    EXPECT_EQ(TMSG_EXECUTE_BUILT_IN, message->dwMessage);
    ++calls;
    if (execute)
      execute(message->strParam);
  }
  std::function<void(const std::string&)> execute;
  int calls{0};
};

class CPublicationTestFileManager : public CGUIWindowFileManager
{
public:
  bool UpdatePane(int pane, const std::string& path) { return Update(pane, path); }
  std::string PublishedPath(int pane) const { return m_Directory[pane]->GetPath(); }
  std::vector<std::string> PublishedLabels(int pane) const
  {
    std::vector<std::string> labels;
    for (int i = 0; i < m_vecItems[pane]->Size(); ++i)
      labels.emplace_back(m_vecItems[pane]->Get(i)->GetLabel());
    return labels;
  }

  std::function<std::unique_ptr<CFileItemList>(const std::string&, bool&)> fetch;
  std::vector<std::string> requestedPaths;

protected:
  std::unique_ptr<CFileItemList> GetDirectory(const std::string& path, bool& cancelled) override
  {
    requestedPaths.emplace_back(path);
    cancelled = false;
    return fetch ? fetch(path, cancelled) : nullptr;
  }
  void UpdateButtons() override {}
};

class CPublicationTestFileBrowser : public CGUIDialogFileBrowser
{
public:
  void UpdatePath(const std::string& path) { Update(path); }
  std::string PublishedPath() const { return m_Directory->GetPath(); }
  std::vector<std::string> PublishedLabels() const
  {
    std::vector<std::string> labels;
    for (int i = 0; i < m_vecItems->Size(); ++i)
      labels.emplace_back(m_vecItems->Get(i)->GetLabel());
    return labels;
  }

  std::function<std::unique_ptr<CFileItemList>(const std::string&, bool&)> fetch;
  std::vector<std::string> requestedPaths;

  std::unique_ptr<CFileItemList> GetDirectoryItems(const std::string& path,
                                                   bool& cancelled) override
  {
    requestedPaths.emplace_back(path);
    cancelled = false;
    return fetch ? fetch(path, cancelled) : nullptr;
  }
};

class CTestMessageTarget : public IMsgTargetCallback
{
public:
  explicit CTestMessageTarget(std::function<void()> onMessage = {})
    : m_onMessage(std::move(onMessage))
  {
  }

  bool OnMessage(CGUIMessage&) override
  {
    ++calls;
    if (m_onMessage)
      m_onMessage();
    return false;
  }

  int calls{0};
  void SetOnMessage(std::function<void()> onMessage) { m_onMessage = std::move(onMessage); }

private:
  std::function<void()> m_onMessage;
};

} // namespace

TEST(TestGUIWindowOnAction, PropagatesToTheParentWhenTheControlsSurvive)
{
  auto parentOffered = std::make_shared<bool>(false);
  CTestWindow window(parentOffered, nullptr);

  const CAction action(ACTION_MOVE_LEFT);
  EXPECT_FALSE(window.OnAction(action));

  // nothing destroyed the controls, so the unhandled action reaches the parent group
  EXPECT_TRUE(*parentOffered);
}

TEST(TestGUIWindowOnAction, StopsPropagatingWhenTheControlsAreDestroyed)
{
  auto parentOffered = std::make_shared<bool>(false);

  // A skin reload destroys every control in the window while the action is being
  // handled. ClearAll() reproduces that: the focused control and its parent are freed
  // before CGUIWindow::OnAction regains control.
  CTestWindow* window = nullptr;
  auto tearDown = [&window]() { window->ClearAll(); };

  CTestWindow instance(parentOffered, tearDown);
  window = &instance;

  const CAction action(ACTION_MOVE_LEFT);
  EXPECT_TRUE(instance.OnAction(action));

  // the parent was freed by the teardown, so it must not have been offered the action
  EXPECT_FALSE(*parentOffered);
}

TEST(TestGUIWindowOnAction, DoesNotDispatchFocusToTheWindowWhenNoDefaultControlExists)
{
  auto parentOffered = std::make_shared<bool>(false);
  int childActions = 0;
  CTestWindow window(parentOffered, [&childActions]() { ++childActions; });
  // Nothing in the window can take focus: no default control, and the last focused control
  // is disabled. The restore must not fall back to focusing the window itself.
  window.GetControl(CHILD_ID)->SetFocus(false);
  static_cast<CCallbackControl*>(window.GetControl(CHILD_ID))->SetFocusable(false);

  EXPECT_FALSE(window.OnAction(CAction(ACTION_MOVE_LEFT)));
  EXPECT_EQ(0, window.GetFocusedControlID());
  EXPECT_EQ(0, childActions);
  EXPECT_FALSE(*parentOffered);
}

TEST(TestGUIWindowOnAction, RecoversFocusToTheLastFocusedControlWithoutADefaultControl)
{
  // The pointer moved off the focused control onto something that cannot take focus. The next
  // key press restores the last focused control even though the window has no default control.
  auto parentOffered = std::make_shared<bool>(false);
  int childActions = 0;
  CTestWindow window(parentOffered, [&childActions]() { ++childActions; });
  window.GetControl(CHILD_ID)->SetFocus(false);

  EXPECT_FALSE(window.OnAction(CAction(ACTION_MOVE_LEFT)));
  EXPECT_EQ(CHILD_ID, window.GetFocusedControlID());
  EXPECT_EQ(1, childActions);
  EXPECT_TRUE(*parentOffered);
}

TEST(TestGUIWindowOnAction, RecoversFocusToTheConfiguredDefaultControl)
{
  auto parentOffered = std::make_shared<bool>(false);
  int childActions = 0;
  CTestWindow window(parentOffered, [&childActions]() { ++childActions; });
  window.SetDefaultControl(CHILD_ID, true);
  window.GetControl(CHILD_ID)->SetFocus(false);

  EXPECT_FALSE(window.OnAction(CAction(ACTION_MOVE_LEFT)));
  EXPECT_EQ(CHILD_ID, window.GetFocusedControlID());
  EXPECT_EQ(1, childActions);
  EXPECT_TRUE(*parentOffered);
}

TEST(TestGUIMediaWindow, EmptyParentListingsDoNotConsumeTheCallStack)
{
  constexpr int EMPTY_PARENT_COUNT = 12000;
  CEmptyParentMediaWindow window(EMPTY_PARENT_COUNT);

  EXPECT_TRUE(window.NavigateToParent());
  EXPECT_EQ("plugin://plugin.video.redlight/", window.CurrentPath());
  EXPECT_EQ(EMPTY_PARENT_COUNT, window.UpdateCount());
}

TEST(TestGUIMediaWindow, SupersededSuccessCannotPublishOverReentrantNavigation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5160;
  auto* window = new CPublicationTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));

  bool nested = false;
  window->fetch = [&](const std::string& path, CFileItemList& items)
  {
    if (path == "memory://old/" && !nested)
    {
      nested = true;
      EXPECT_TRUE(window->UpdatePath("memory://new/"));
    }
    items.SetPath(path);
    items.Add(CFileItemPtr(new CFileItem(path == "memory://old/" ? "old result" : "new result")));
    return true;
  };

  EXPECT_FALSE(window->UpdatePath("memory://old/"));
  EXPECT_EQ("memory://new/", window->PublishedPath());
  const auto labels = window->PublishedLabels();
  EXPECT_NE(std::find(labels.begin(), labels.end(), "new result"), labels.end());
  EXPECT_EQ(std::find(labels.begin(), labels.end(), "old result"), labels.end());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, RetrievedDirectoryFinalizesBeforePublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5160;
  auto* window = new CRawDirectoryTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "memory://prepared/";
  window->fetch = [&](const std::string& requested, CFileItemList& items)
  {
    EXPECT_TRUE(window->finalizedPaths.empty());
    items.SetPath(requested);
    items.Add(std::make_shared<CFileItem>("prepared item"));
    return true;
  };
  EXPECT_TRUE(window->UpdatePath(path));
  EXPECT_EQ((std::vector<std::string>{path}), window->finalizedPaths);
  EXPECT_EQ(path, window->PublishedPath());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, FailedRetrievedDirectoryNeverFinalizes)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5160;
  auto* window = new CRawDirectoryTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  window->fetch = [](const std::string& requested, CFileItemList& items)
  {
    items.SetPath(requested);
    items.Add(std::make_shared<CFileItem>("partial result"));
    return false;
  };
  CFileItemList items;
  EXPECT_FALSE(window->GetDirectory("memory://failed/", items));
  EXPECT_TRUE(window->finalizedPaths.empty());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, SupersededRawDirectoryNeverFinalizesOrPublishes)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5160;
  auto* window = new CRawDirectoryTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string older = "memory://old/";
  const std::string newer = "memory://new/";
  window->fetch = [&](const std::string& requested, CFileItemList& items)
  {
    if (requested == older)
    {
      EXPECT_TRUE(window->UpdatePath(newer));
    }
    items.SetPath(requested);
    items.Add(std::make_shared<CFileItem>(requested));
    return true;
  };
  EXPECT_FALSE(window->UpdatePath(older));
  EXPECT_EQ((std::vector<std::string>{newer}), window->finalizedPaths);
  EXPECT_EQ(newer, window->PublishedPath());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, ColdPluginActivationWithReturnPreparesHistoryBeforeRefresh)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CColdPluginTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.playback/";
  window->fetch = [](const std::string& requested, CFileItemList& items)
  {
    items.SetPath(requested);
    auto item = std::make_shared<CFileItem>("first listing");
    item->SetPath(requested + "item");
    item->SetLabelPreformatted(true);
    items.Add(item);
    return true;
  };

  // A real cold-entry message with the return parameter sets the start
  // directory to the requested plugin, so OnInitWindow rebuilds its history.
  // Unlike the playback-return tests, no Update has prepopulated the listing.
  CGUIMessage init(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_HOME, WINDOW_VIDEO_NAV);
  init.SetStringParams({path, "return"});
  ASSERT_TRUE(window->OnMessage(init));
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(0, window->UnfilteredCount());
  EXPECT_TRUE(window->requestedPaths.empty());
  manager.DispatchThreadMessages();
  EXPECT_EQ((std::vector<std::string>{path}), window->requestedPaths);
  EXPECT_EQ(1, window->UnfilteredCount());
  const auto labels = window->PublishedLabels();
  EXPECT_NE(std::find(labels.begin(), labels.end(), "first listing"), labels.end());
  // There must not be a second refresh for the same activation.
  manager.DispatchThreadMessages();
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(WINDOW_VIDEO_NAV);
}

TEST(TestGUIMediaWindow, FullscreenReturnRetainsPublishedPluginListingBeforeRefresh)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CPlaybackReturnTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.playback/";
  int fetches = 0;
  window->fetch = [&](const std::string& requested, CFileItemList& items)
  {
    items.SetPath(requested);
    auto item = std::make_shared<CFileItem>(++fetches == 1 ? "original" : "refreshed");
    item->SetPath("memory://item/");
    item->SetLabelPreformatted(true);
    items.Add(item);
    return true;
  };
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(1, window->UnfilteredCount());
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1, window->UnfilteredCount());
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1, fetches);
  manager.DispatchThreadMessages();
  EXPECT_EQ(2, fetches);
  EXPECT_NE(original, window->PublishedLabels());
  manager.Remove(WINDOW_VIDEO_NAV);
}

TEST(TestGUIMediaWindow, RetainedPluginListingAndRefreshCannotSurviveNewerNavigation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CPlaybackReturnTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.playback/";
  const std::string newer = "plugin://test.playback/newer/";
  window->fetch = [](const std::string& requested, CFileItemList& items)
  {
    items.SetPath(requested);
    auto item = std::make_shared<CFileItem>(requested);
    item->SetPath(requested + "item");
    item->SetLabelPreformatted(true);
    items.Add(item);
    return true;
  };
  ASSERT_TRUE(window->UpdatePath(path));
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  ASSERT_TRUE(window->UpdatePath(newer));
  const auto requested = window->requestedPaths;
  manager.DispatchThreadMessages();
  EXPECT_EQ(requested, window->requestedPaths);
  EXPECT_EQ(newer, window->PublishedPath());
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  window->ReturnForTest(WINDOW_HOME);
  EXPECT_EQ(0, window->UnfilteredCount());
  // Ordinary navigation still follows the existing deferred refresh path.
  manager.DispatchThreadMessages();
  EXPECT_EQ(newer, window->PublishedPath());
  window->LeaveForTest(WINDOW_HOME);
  EXPECT_EQ(0, window->UnfilteredCount());
  manager.Remove(WINDOW_VIDEO_NAV);
}

TEST(TestGUIMediaWindow, QueuedPluginRefreshCannotTransferToSameIdReplacement)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  const std::string path = "plugin://test.playback/";
  auto fetch = [](const std::string& requested, CFileItemList& items)
  {
    items.SetPath(requested);
    auto item = std::make_shared<CFileItem>("item");
    item->SetPath(requested + "item");
    item->SetLabelPreformatted(true);
    items.Add(item);
    return true;
  };
  auto* original = new CPlaybackReturnTestMediaWindow;
  ASSERT_TRUE(manager.Add(original));
  original->fetch = fetch;
  ASSERT_TRUE(original->UpdatePath(path));
  original->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  original->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  manager.Remove(WINDOW_VIDEO_NAV);

  auto* replacement = new CPlaybackReturnTestMediaWindow;
  ASSERT_TRUE(manager.Add(replacement));
  replacement->fetch = fetch;
  ASSERT_TRUE(replacement->UpdatePath(path));
  replacement->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  replacement->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  // A queued message from the old registration must not run a second refresh.
  manager.DispatchThreadMessages();
  EXPECT_EQ(2u, replacement->requestedPaths.size());
  EXPECT_EQ(path, replacement->PublishedPath());
  manager.Remove(WINDOW_VIDEO_NAV);
}

TEST(TestGUIMediaWindow, ForegroundCancellationDoesNotJoinPrivateWorker)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CForegroundDirectoryTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.foreground.cancel/";
  g_directoryCache.ClearDirectory(CURL(path));
  auto backend = window->backend;
  std::thread worker;
  std::atomic_bool retired{false};
  window->wait = [&](CEvent&)
  {
    worker = std::thread([work = window->TakeWork(), &retired]
    {
      work();
      retired.store(true);
    });
    EXPECT_TRUE(backend->entered.Wait(std::chrono::seconds(5)));
    return false; // Simulate the existing busy dialog's Back/cancel result.
  };
  bool cancelled = false;
  EXPECT_FALSE(window->Fetch(path, cancelled));
  EXPECT_TRUE(cancelled);
  EXPECT_EQ(1, backend->cancellations.load());
  EXPECT_FALSE(retired.load());
  CFileItemList before;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), before, true));
  // The worker has not been released. Removing the window cannot destroy its
  // private request or grant its eventual result any cache authority.
  manager.Remove(window->GetID());
  backend->finish.Set();
  if (worker.joinable())
    worker.join();
  CFileItemList after;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), after, true));
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, ForegroundSupersessionCancelsOldRequestAndAcceptsNewResult)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CForegroundDirectoryTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string older = "plugin://test.foreground.older/";
  const std::string newer = "plugin://test.foreground.newer/";
  g_directoryCache.ClearDirectory(CURL(older));
  g_directoryCache.ClearDirectory(CURL(newer));
  auto oldBackend = window->backend;
  auto newBackend = std::make_shared<CControlledIndependentRefreshBackend>();
  newBackend->finish.Set();
  std::thread oldWorker;
  bool nested = false;
  window->wait = [&](CEvent& completed)
  {
    auto work = window->TakeWork();
    if (nested)
    {
      std::thread worker(std::move(work));
      worker.join();
      return completed.Wait(std::chrono::milliseconds(0));
    }
    oldWorker = std::thread(std::move(work));
    EXPECT_TRUE(oldBackend->entered.Wait(std::chrono::seconds(5)));
    nested = true;
    window->backend = newBackend;
    bool cancelled = false;
    auto items = window->Fetch(newer, cancelled);
    EXPECT_TRUE(items);
    EXPECT_FALSE(cancelled);
    if (items)
    {
      EXPECT_EQ(newer, items->GetPath());
    }
    return completed.Wait(std::chrono::milliseconds(0));
  };
  bool cancelled = false;
  EXPECT_FALSE(window->Fetch(older, cancelled));
  EXPECT_TRUE(cancelled);
  EXPECT_EQ(1, oldBackend->cancellations.load());
  EXPECT_EQ(0, newBackend->cancellations.load());
  oldBackend->finish.Set();
  if (oldWorker.joinable())
    oldWorker.join();
  CFileItemList oldItems;
  CFileItemList newItems;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(older), oldItems, true));
  EXPECT_TRUE(g_directoryCache.GetDirectory(CURL(newer), newItems, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(older));
  g_directoryCache.ClearDirectory(CURL(newer));
}

TEST(TestGUIMediaWindow, ForegroundRetirementBoundsReplacementAdmission)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CForegroundDirectoryTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.foreground.bounded/";
  g_directoryCache.ClearDirectory(CURL(path));
  std::vector<std::function<void()>> retiring;
  window->wait = [&](CEvent&)
  {
    retiring.emplace_back(window->TakeWork());
    return false;
  };
  for (int i = 0; i < 3; ++i)
  {
    bool cancelled = false;
    EXPECT_FALSE(window->Fetch(path, cancelled));
    EXPECT_TRUE(cancelled);
  }
  EXPECT_EQ(2u, retiring.size());
  for (auto& work : retiring)
    work();
  retiring.clear();
  bool cancelled = false;
  EXPECT_FALSE(window->Fetch(path, cancelled));
  EXPECT_TRUE(cancelled);
  EXPECT_EQ(1u, retiring.size());
  for (auto& work : retiring)
    work();
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, ForegroundShutdownRevokesQueuedPreparationBeforeAdmission)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CForegroundDirectoryTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.foreground.shutdown/";
  g_directoryCache.ClearDirectory(CURL(path));
  auto backend = window->backend;
  window->wait = [&](CEvent& completed)
  {
    CGUIMediaWindow::CancelOutstandingDirectoryPreparation();
    CGUIMediaWindow::CancelOutstandingDirectoryPreparation();
    return completed.Wait(std::chrono::milliseconds(0));
  };
  bool cancelled = false;
  EXPECT_FALSE(window->Fetch(path, cancelled));
  EXPECT_TRUE(cancelled);
  auto work = window->TakeWork();
  manager.Remove(window->GetID());
  backend->finish.Set();
  ASSERT_TRUE(work);
  work();
  EXPECT_EQ(0, backend->calls.load());
  EXPECT_EQ(1, backend->cancellations.load());
  CFileItemList after;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), after, true));
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncColdPluginActivationDefersSuccessfulPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncColdForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.foreground.cold/";
  g_directoryCache.ClearDirectory(CURL(path));
  CGUIMessage init(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_HOME, WINDOW_VIDEO_NAV);
  init.SetStringParams({path, "return"});
  ASSERT_TRUE(window->OnMessage(init));
  EXPECT_EQ(0, window->UnfilteredCount());
  manager.DispatchThreadMessages();
  ASSERT_TRUE(window->HasWork());
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_EQ(0, window->UnfilteredCount());
  auto work = window->TakeWork();
  window->backend->finish.Set();
  work();
  EXPECT_EQ(0, window->UnfilteredCount());
  manager.DispatchThreadMessages();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(1, window->UnfilteredCount());
  EXPECT_EQ(1, window->finalizations);
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncForwardAcquisitionFailureRetainsListingWithoutFallback)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.failure.previous/acquire/";
  const std::string next = "plugin://test.async.failure.next/acquire/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto labels = window->PublishedLabels();
  const auto history = window->HistoryAt(1);
  ASSERT_TRUE(window->Admit(next));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  if (auto retry = window->TakeWork())
  {
    retry();
    manager.DispatchThreadMessages();
  }
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(labels, window->PublishedLabels());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(history, window->HistoryAt(1));
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->TakeWork());
  EXPECT_FALSE(window->cancel);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncForwardFinalizationFailureRetainsListingWithoutFallback)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.failure.previous/finalize/";
  const std::string next = "plugin://test.async.failure.next/finalize/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto labels = window->PublishedLabels();
  const auto history = window->HistoryAt(1);
  ASSERT_TRUE(window->Admit(next));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->finalizeSuccess = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(labels, window->PublishedLabels());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(history, window->HistoryAt(1));
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->TakeWork());
  EXPECT_FALSE(window->cancel);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncColdFailureAdmitsPrivateRootRecovery)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncColdForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.failure.cold/root-success/";
  const std::string root = window->GetRootPath();
  g_directoryCache.ClearDirectory(CURL(path));
  g_directoryCache.ClearDirectory(CURL(root));
  CGUIMessage init(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_HOME, WINDOW_VIDEO_NAV);
  init.SetStringParams({path, "return"});
  ASSERT_TRUE(window->OnMessage(init));
  manager.DispatchThreadMessages();
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(0, window->UnfilteredCount());
  EXPECT_EQ(0, window->rootBackend->calls.load());
  auto recovery = window->TakeWork();
  ASSERT_TRUE(recovery);
  window->rootBackend->finish.Set();
  recovery();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(0, window->finalizations);
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->rootBackend->calls.load());
  EXPECT_EQ(root, window->PublishedPath());
  EXPECT_EQ(1, window->finalizations);
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_FALSE(window->HasWork());
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
  g_directoryCache.ClearDirectory(CURL(root));
}

TEST(TestGUIMediaWindow, AsyncColdFailureRecoversActualVirtualRootShares)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncColdRootSharesTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.failure.cold/actual-root/";
  const std::string root = window->GetRootPath();
  g_directoryCache.ClearDirectory(CURL(path));
  CGUIMessage init(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_HOME, WINDOW_VIDEO_NAV);
  init.SetStringParams({path, "return"});
  ASSERT_TRUE(window->OnMessage(init));
  manager.DispatchThreadMessages();
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(0, window->UnfilteredCount());
  EXPECT_EQ(0, window->rootBackend->calls.load());
  auto recovery = window->TakeWork();
  ASSERT_TRUE(recovery);
  recovery();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(0, window->finalizations);
  manager.DispatchThreadMessages();
  EXPECT_EQ(root, window->PublishedPath());
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ(1, window->UnfilteredCount());
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_FALSE(window->HasWork());
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncColdRootRecoveryFailureIsTerminal)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncColdForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.failure.cold/root-failure/";
  const std::string root = window->GetRootPath();
  g_directoryCache.ClearDirectory(CURL(path));
  g_directoryCache.ClearDirectory(CURL(root));
  CGUIMessage init(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_HOME, WINDOW_VIDEO_NAV);
  init.SetStringParams({path, "return"});
  ASSERT_TRUE(window->OnMessage(init));
  manager.DispatchThreadMessages();
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(0, window->UnfilteredCount());
  EXPECT_EQ(0, window->rootBackend->calls.load());
  auto recovery = window->TakeWork();
  ASSERT_TRUE(recovery);
  window->rootBackend->succeed = false;
  window->rootBackend->finish.Set();
  recovery();
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->rootBackend->calls.load());
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(0, window->finalizations);
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_FALSE(window->HasWork());
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
  g_directoryCache.ClearDirectory(CURL(root));
}

TEST(TestGUIMediaWindow, AsyncColdRootRecoveryCannotPublishAfterDeinitialization)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncColdForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.failure.cold/root-revoked/";
  const std::string root = window->GetRootPath();
  g_directoryCache.ClearDirectory(CURL(path));
  g_directoryCache.ClearDirectory(CURL(root));
  CGUIMessage init(GUI_MSG_WINDOW_INIT, 0, 0, WINDOW_HOME, WINDOW_VIDEO_NAV);
  init.SetStringParams({path, "return"});
  ASSERT_TRUE(window->OnMessage(init));
  manager.DispatchThreadMessages();
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(0, window->UnfilteredCount());
  EXPECT_EQ(0, window->rootBackend->calls.load());
  auto recovery = window->TakeWork();
  ASSERT_TRUE(recovery);
  window->rootBackend->finish.Set();
  recovery();
  window->DeinitForTest();
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->rootBackend->calls.load());
  EXPECT_NE(root, window->PublishedPath());
  EXPECT_EQ(0, window->finalizations);
  EXPECT_TRUE(window->requestedPaths.empty());
  EXPECT_FALSE(window->HasWork());
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
  g_directoryCache.ClearDirectory(CURL(root));
}

TEST(TestGUIMediaWindow, AsyncForegroundNavigationPublishesOnlyOnOwnerCompletion)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string oldPath = "memory://original/";
  const std::string path = "plugin://test.async.foreground.accept/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(oldPath));
  const auto original = window->PublishedLabels();
  ASSERT_TRUE(window->Admit(path));
  EXPECT_EQ(oldPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ(oldPath, window->PublishedPath());
  CFileItemList before;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), before, true));
  manager.DispatchThreadMessages();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ(1, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList after;
  EXPECT_TRUE(g_directoryCache.GetDirectory(CURL(path), after, true));
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncForegroundCancellationRejectsLateCompletion)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string oldPath = "memory://original/";
  const std::string path = "plugin://test.async.foreground.cancel/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(oldPath));
  ASSERT_TRUE(window->Admit(path));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  auto backend = window->backend;
  std::thread worker(std::move(work));
  EXPECT_TRUE(backend->entered.Wait(std::chrono::seconds(5)));
  window->CancelProgress();
  manager.DispatchThreadMessages();
  EXPECT_EQ(oldPath, window->PublishedPath());
  EXPECT_EQ(1, backend->cancellations.load());
  backend->finish.Set();
  worker.join();
  manager.DispatchThreadMessages();
  EXPECT_EQ(oldPath, window->PublishedPath());
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(0, window->publications);
  CFileItemList after;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), after, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncForegroundSupersessionRejectsQueuedResult)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string older = "plugin://test.async.foreground.old/";
  const std::string newer = "plugin://test.async.foreground.new/";
  g_directoryCache.ClearDirectory(CURL(older));
  g_directoryCache.ClearDirectory(CURL(newer));
  ASSERT_TRUE(window->UpdatePath("memory://original/"));
  ASSERT_TRUE(window->Admit(older));
  const auto staleCancel = window->cancel;
  auto oldWork = window->TakeWork();
  ASSERT_TRUE(oldWork);
  window->backend->finish.Set();
  oldWork();
  // The old success is queued but has no publication authority after admission.
  ASSERT_TRUE(window->Admit(newer));
  auto newWork = window->TakeWork();
  ASSERT_TRUE(newWork);
  staleCancel();
  manager.DispatchThreadMessages();
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(0, window->publications);
  newWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ(newer, window->PublishedPath());
  EXPECT_EQ(1, window->publications);
  CFileItemList oldCache;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(older), oldCache, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(older));
  g_directoryCache.ClearDirectory(CURL(newer));
}

TEST(TestGUIMediaWindow, AsyncParentHistoryCommitsOnlyOnAcceptedPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string grandparent = "plugin://test.async.parent.commit/grand/";
  const std::string parent = "plugin://test.async.parent.commit/parent/";
  const std::string child = "plugin://test.async.parent.commit/child/";
  const std::string parentFilter = "plugin://test.async.parent.commit/filter-context/";
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
  ASSERT_TRUE(window->UpdatePath(child));
  window->SetParentHistory(grandparent, parent, parentFilter, child);
  ASSERT_TRUE(window->NavigateParent());
  EXPECT_EQ(child, window->PublishedPath());
  EXPECT_EQ(child, window->HistoryAt());
  EXPECT_EQ(child.substr(0, child.size() - 1), window->HistoryAt(1));
  EXPECT_EQ("special://test/node.xml/", window->HistoryAt(2));
  EXPECT_EQ(parent, window->HistoryAt(3));
  EXPECT_EQ(child, window->FilterPath());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  EXPECT_EQ(child, window->PublishedPath());
  EXPECT_EQ(child, window->HistoryAt());
  EXPECT_EQ(child.substr(0, child.size() - 1), window->HistoryAt(1));
  EXPECT_EQ("special://test/node.xml/", window->HistoryAt(2));
  EXPECT_EQ(parent, window->HistoryAt(3));
  EXPECT_EQ(child, window->FilterPath());
  EXPECT_EQ(0, window->finalizations);
  manager.DispatchThreadMessages();
  EXPECT_EQ(parent, window->PublishedPath());
  EXPECT_EQ(parent, window->HistoryAt());
  EXPECT_EQ(grandparent, window->HistoryAt(1));
  EXPECT_EQ(parentFilter, window->FilterPath());
  EXPECT_EQ(grandparent, window->finalizedParentItemPath);
  EXPECT_EQ(1, window->publications);
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ(grandparent, window->HistoryAt(1));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
}

TEST(TestGUIMediaWindow, AsyncParentCancellationPreservesHistoryAndFilter)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string grandparent = "plugin://test.async.parent.cancel/grand/";
  const std::string parent = "plugin://test.async.parent.cancel/parent/";
  const std::string child = "plugin://test.async.parent.cancel/child/";
  const std::string parentFilter = "plugin://test.async.parent.cancel/filter-context/";
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
  ASSERT_TRUE(window->UpdatePath(child));
  window->SetParentHistory(grandparent, parent, parentFilter, child);
  ASSERT_TRUE(window->NavigateParent());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work(); // success is queued but not yet accepted
  window->CancelProgress();
  manager.DispatchThreadMessages();
  EXPECT_EQ(child, window->PublishedPath());
  EXPECT_EQ(child, window->HistoryAt());
  EXPECT_EQ(child.substr(0, child.size() - 1), window->HistoryAt(1));
  EXPECT_EQ("special://test/node.xml/", window->HistoryAt(2));
  EXPECT_EQ(parent, window->HistoryAt(3));
  EXPECT_EQ(child, window->FilterPath());
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(0, window->publications);
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(parent), cached, true));
  // Back again must request the same parent rather than skipping another level.
  ASSERT_TRUE(window->NavigateParent());
  auto retry = window->TakeWork();
  ASSERT_TRUE(retry);
  retry();
  manager.DispatchThreadMessages();
  EXPECT_EQ(parent, window->PublishedPath());
  EXPECT_EQ(grandparent, window->HistoryAt(1));
  EXPECT_EQ(parentFilter, window->FilterPath());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
}

TEST(TestGUIMediaWindow, AsyncParentFailurePreservesPublishedHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string grandparent = "plugin://test.async.parent.failure/grand/";
  const std::string parent = "plugin://test.async.parent.failure/parent/";
  const std::string child = "plugin://test.async.parent.failure/child/";
  const std::string parentFilter = "plugin://test.async.parent.failure/filter-context/";
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
  ASSERT_TRUE(window->UpdatePath(child));
  window->SetParentHistory(grandparent, parent, parentFilter, child);
  ASSERT_TRUE(window->NavigateParent());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(child, window->PublishedPath());
  EXPECT_EQ(child, window->HistoryAt());
  EXPECT_EQ(child.substr(0, child.size() - 1), window->HistoryAt(1));
  EXPECT_EQ("special://test/node.xml/", window->HistoryAt(2));
  EXPECT_EQ(parent, window->HistoryAt(3));
  EXPECT_EQ(child, window->FilterPath());
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  EXPECT_FALSE(window->TakeWork());
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(parent), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
}

TEST(TestGUIMediaWindow, AsyncParentFinalizationFailurePreservesPublishedHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string grandparent = "plugin://test.async.parent.finalization-failure/grand/";
  const std::string parent = "plugin://test.async.parent.finalization-failure/parent/";
  const std::string child = "plugin://test.async.parent.finalization-failure/child/";
  const std::string parentFilter = "plugin://test.async.parent.finalization-failure/filter-context/";
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
  ASSERT_TRUE(window->UpdatePath(child));
  window->SetParentHistory(grandparent, parent, parentFilter, child);
  ASSERT_TRUE(window->NavigateParent());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->finalizeSuccess = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(child, window->PublishedPath());
  EXPECT_EQ(child, window->HistoryAt());
  EXPECT_EQ(child.substr(0, child.size() - 1), window->HistoryAt(1));
  EXPECT_EQ("special://test/node.xml/", window->HistoryAt(2));
  EXPECT_EQ(parent, window->HistoryAt(3));
  EXPECT_EQ(child, window->FilterPath());
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  EXPECT_FALSE(window->TakeWork());
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(parent), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
}

TEST(TestGUIMediaWindow, AsyncParentSupersessionCannotConsumeHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string grandparent = "plugin://test.async.parent.supersession/grand/";
  const std::string parent = "plugin://test.async.parent.supersession/parent/";
  const std::string child = "plugin://test.async.parent.supersession/child/";
  const std::string parentFilter = "plugin://test.async.parent.supersession/filter-context/";
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
  ASSERT_TRUE(window->UpdatePath(child));
  window->SetParentHistory(grandparent, parent, parentFilter, child);
  const std::string replacement = "plugin://test.async.parent.supersession/replacement/";
  g_directoryCache.ClearDirectory(CURL(replacement));
  ASSERT_TRUE(window->NavigateParent());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  ASSERT_TRUE(window->Admit(replacement));
  auto newWork = window->TakeWork();
  ASSERT_TRUE(newWork);
  manager.DispatchThreadMessages();
  EXPECT_EQ(child, window->PublishedPath());
  EXPECT_EQ(child, window->HistoryAt());
  EXPECT_EQ(child.substr(0, child.size() - 1), window->HistoryAt(1));
  EXPECT_EQ("special://test/node.xml/", window->HistoryAt(2));
  EXPECT_EQ(parent, window->HistoryAt(3));
  EXPECT_EQ(child, window->FilterPath());
  EXPECT_EQ(0, window->publications);
  newWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ(replacement, window->PublishedPath());
  EXPECT_EQ(replacement, window->HistoryAt());
  EXPECT_EQ(child, window->HistoryAt(1));
  EXPECT_EQ(1, window->publications);
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(parent), cached, true));
  g_directoryCache.ClearDirectory(CURL(replacement));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
}

TEST(TestGUIMediaWindow, AsyncEmptyParentPublicationAdmitsNextParent)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string grandparent = "plugin://test.async.parent.empty/grand/";
  const std::string parent = "plugin://test.async.parent.empty/parent/";
  const std::string child = "plugin://test.async.parent.empty/child/";
  const std::string parentFilter = "plugin://test.async.parent.empty/filter-context/";
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
  ASSERT_TRUE(window->UpdatePath(child));
  window->SetParentHistory(grandparent, parent, parentFilter, child);
  window->emptyPublishedPath = parent;
  window->backend->empty = true;
  ASSERT_TRUE(window->NavigateParent());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  EXPECT_EQ(child, window->PublishedPath());
  manager.DispatchThreadMessages();
  // The empty parent was accepted, but the next private worker has not run.
  EXPECT_EQ(parent, window->PublishedPath());
  EXPECT_EQ(parent, window->HistoryAt());
  EXPECT_EQ(grandparent, window->HistoryAt(1));
  EXPECT_EQ(1, window->publications);
  auto next = window->TakeWork();
  ASSERT_TRUE(next);
  window->backend->empty = false;
  next();
  EXPECT_EQ(parent, window->PublishedPath());
  manager.DispatchThreadMessages();
  EXPECT_EQ(grandparent, window->PublishedPath());
  EXPECT_EQ(grandparent, window->HistoryAt());
  EXPECT_EQ(window->GetRootPath(), window->HistoryAt(1));
  EXPECT_EQ(2, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(parent));
  g_directoryCache.ClearDirectory(CURL(grandparent));
}

TEST(TestGUIMediaWindow, AsyncMessageRefreshPublishesOnlyOnOwnerCompletion)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.message.refresh/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  window->OnMessage(refresh);
  EXPECT_EQ(original, window->PublishedLabels());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0, window->publications);
  manager.DispatchThreadMessages();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_NE(original, window->PublishedLabels());
  EXPECT_EQ(1, window->publications);
  EXPECT_FALSE(window->cancel);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncMessageRefreshFinalizationFailurePreservesListing)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.message.failed-refresh/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  refresh.SetStringParam(path);
  window->OnMessage(refresh);
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->finalizeSuccess = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncMessageRefreshAcquisitionFailurePreservesListing)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.message.acquire-failure/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  window->OnMessage(refresh);
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  EXPECT_FALSE(window->TakeWork());
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncMessageRefreshDoesNotSupersedeAdmittedNavigation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.message.current/";
  const std::string next = "plugin://test.async.message.next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  ASSERT_TRUE(window->Admit(next));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  window->OnMessage(refresh);
  CGUIMessage changed(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_PATH);
  changed.SetStringParam(current);
  window->OnMessage(changed);
  CGUIMessage redirect(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  redirect.SetStringParam("plugin://test.async.message.nested-redirect/");
  window->OnMessage(redirect);
  EXPECT_FALSE(window->TakeWork());
  EXPECT_EQ(0, window->backend->cancellations.load());
  EXPECT_EQ(current, window->PublishedPath());
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_EQ(1, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncMessagePathRefreshPublishesThroughContinuation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.message.update-path/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE_PATH);
  refresh.SetStringParam(path);
  window->OnMessage(refresh);
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(original, window->PublishedLabels());
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_NE(original, window->PublishedLabels());
  EXPECT_EQ(1, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, AsyncMessageRedirectPublishesOnlyOnOwnerCompletion)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.redirect.success/current/";
  const std::string next = "plugin://test.async.redirect.success/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto precedingHistory = window->HistoryAt(1);
  CGUIMessage redirect(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  redirect.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(redirect));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous Update() fallback.
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(0, window->finalizations);
  CFileItemList before;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(next), before, true));
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_EQ(next, window->HistoryAt());
  EXPECT_EQ(current, window->HistoryAt(1));
  EXPECT_EQ(precedingHistory, window->HistoryAt(2));
  EXPECT_NE(original, window->PublishedLabels());
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ(1, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList after;
  EXPECT_TRUE(g_directoryCache.GetDirectory(CURL(next), after, true));
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncMessageRedirectAcquisitionFailurePreservesHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.redirect.acquire-failure/current/";
  const std::string next = "plugin://test.async.redirect.acquire-failure/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto precedingHistory = window->HistoryAt(1);
  CGUIMessage redirect(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  redirect.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(redirect));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous Update() fallback.
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(precedingHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  EXPECT_FALSE(window->TakeWork());
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(next), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncMessageRedirectFinalizationFailurePreservesHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.redirect.finalize-failure/current/";
  const std::string next = "plugin://test.async.redirect.finalize-failure/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto precedingHistory = window->HistoryAt(1);
  CGUIMessage redirect(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  redirect.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(redirect));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous Update() fallback.
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->finalizeSuccess = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(precedingHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  EXPECT_FALSE(window->TakeWork());
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(next), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncMessageRedirectCancellationRejectsQueuedSuccess)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.redirect.cancel/current/";
  const std::string next = "plugin://test.async.redirect.cancel/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto precedingHistory = window->HistoryAt(1);
  CGUIMessage redirect(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  redirect.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(redirect));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous Update() fallback.
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work(); // Successful acquisition, but the owner has not accepted it yet.
  window->CancelProgress();
  manager.DispatchThreadMessages();
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(precedingHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  EXPECT_FALSE(window->TakeWork());
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(next), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncHistoryResetPublishesProjectedHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CHistoryResetTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.history.previous/success/";
  const std::string next = window->rootPath + "success/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto previousHistory = window->HistoryAt(1);
  CGUIMessage reset(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE, 1);
  reset.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(reset));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(0, window->finalizations);
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_EQ(next, window->HistoryAt());
  // The existing history algorithm strips the slash from a plugin host root.
  const auto rootHistory = window->rootPath.substr(0, window->rootPath.size() - 1);
  EXPECT_EQ(rootHistory, window->HistoryAt(1));
  EXPECT_EQ(rootHistory, window->finalizedParentItemPath);
  EXPECT_TRUE(window->HistoryAt(2).empty());
  EXPECT_EQ(1, window->publications);
  EXPECT_FALSE(window->cancel);
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncHistoryResetCancellationPreservesHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CHistoryResetTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.history.previous/cancel/";
  const std::string next = window->rootPath + "cancel/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto previousHistory = window->HistoryAt(1);
  CGUIMessage reset(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE, 1);
  reset.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(reset));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  window->CancelProgress();
  manager.DispatchThreadMessages();
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(next), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncSearchResultPublishesOwnedSelectionAndHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.search-result.previous/owned/";
  const std::string next = "videodb://movies/titles/987654321/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  CFileItem result(next + "refreshed", false);
  const std::string selected = result.GetPath();
  ASSERT_TRUE(window->AdmitSearch(next, result, true));
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  result.SetPath("plugin://test.search-result.changed/");
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_EQ(next, window->HistoryAt());
  EXPECT_EQ((std::vector<std::string>{selected}), window->selections);
  EXPECT_EQ((std::vector<std::string>{next}), window->selectionListings);
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncSearchResultClearsFlattenedHistoryAfterPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.search-result.previous/flatten/";
  const std::string next = "videodb://movies/titles/987654322/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  CFileItem result(next + "refreshed", false);
  const std::string selected = result.GetPath();
  ASSERT_TRUE(window->AdmitSearch(next, result, false));
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_TRUE(window->HistoryAt().empty());
  EXPECT_EQ((std::vector<std::string>{selected}), window->selections);
  EXPECT_EQ((std::vector<std::string>{next}), window->selectionListings);
  EXPECT_EQ(1, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncSearchResultCancellationRejectsPreparedSelection)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.search-result.previous/cancel/";
  const std::string next = "plugin://test.search-result.cancel/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt(1);
  CFileItem result(next + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(next, result, true));
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  window->CancelProgress();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(history, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_FALSE(window->TakeWork());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncSearchResultFailurePreservesListingHistoryAndSelection)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.search-result.previous/failed/";
  const std::string next = "plugin://test.search-result.failed/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt(1);
  CFileItem result(next + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(next, result, true));
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  if (auto retry = window->TakeWork())
  {
    retry();
    manager.DispatchThreadMessages();
  }
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(history, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_FALSE(window->TakeWork());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncSearchResultFinalizationFailurePreservesListingHistoryAndSelection)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.search-result.previous/finalize/";
  const std::string next = "plugin://test.search-result.finalize/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt(1);
  CFileItem result(next + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(next, result, true));
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->finalizeSuccess = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(history, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_FALSE(window->TakeWork());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncSearchResultSupersededPublicationCannotSelect)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.search-result.previous/supersede/";
  const std::string next = "plugin://test.search-result.supersede/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  CFileItem result(next + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(next, result, true));
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->supersedeSelection = true;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_EQ(1, window->publications);
  EXPECT_TRUE(window->selections.empty());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncSearchResultRejectsActiveFilter)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.search-result.previous/filter/";
  const std::string next = "plugin://test.search-result.filter/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  CFileItem result(next + "refreshed", false);
  window->SetFilterPathForTest("videodb://movies/titles/?filter=active");
  EXPECT_FALSE(window->AdmitSearch(next, result, true));
  EXPECT_FALSE(window->TakeWork());
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncTextFilterMessageRefreshPublishesOnlyAtAcceptance)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.filtered.messagerefreshpublishesonlyatacceptance/current/";
  const std::string next = "plugin://test.filtered.messagerefreshpublishesonlyatacceptance/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  window->FilterForTest("original");
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  ASSERT_EQ("original", window->GetProperty("filter").asString());
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  window->OnMessage(refresh);
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  EXPECT_EQ(1u, window->requestedPaths.size());
  window->backend->finish.Set();
  work();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_TRUE(window->GetProperty("filter").asString().empty());
  EXPECT_NE(original, window->PublishedLabels());
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncTextFilterRedirectRetainsFilterOnFinalizationFailure)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.filtered.redirectretainsfilteronfinalizationfailure/current/";
  const std::string next = "plugin://test.filtered.redirectretainsfilteronfinalizationfailure/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  window->FilterForTest("original");
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  ASSERT_EQ("original", window->GetProperty("filter").asString());
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  refresh.SetStringParam(next);
  window->OnMessage(refresh);
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  EXPECT_EQ(1u, window->requestedPaths.size());
  window->finalizeSuccess = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncTextFilterRedirectClearsFilterAtAcceptedPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.filtered.redirectclearsfilteratacceptedpublication/current/";
  const std::string next = "plugin://test.filtered.redirectclearsfilteratacceptedpublication/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  window->FilterForTest("original");
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  ASSERT_EQ("original", window->GetProperty("filter").asString());
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  refresh.SetStringParam(next);
  window->OnMessage(refresh);
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  EXPECT_EQ(1u, window->requestedPaths.size());
  window->backend->finish.Set();
  work();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_TRUE(window->GetProperty("filter").asString().empty());
  EXPECT_NE(original, window->PublishedLabels());
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncTextFilterSearchSelectsAfterAcceptedPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.filtered.searchselectsafteracceptedpublication/current/";
  const std::string next = "plugin://test.filtered.searchselectsafteracceptedpublication/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  window->FilterForTest("original");
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  ASSERT_EQ("original", window->GetProperty("filter").asString());
  CFileItem result(next + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(next, result, false));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  EXPECT_EQ(1u, window->requestedPaths.size());
  window->backend->finish.Set();
  work();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_TRUE(window->GetProperty("filter").asString().empty());
  EXPECT_NE(original, window->PublishedLabels());
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ((std::vector<std::string>{result.GetPath()}), window->selections);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncTextFilterSearchCancellationRetainsFilterAndSelection)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.filtered.searchcancellationretainsfilterandselection/current/";
  const std::string next = "plugin://test.filtered.searchcancellationretainsfilterandselection/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  window->FilterForTest("original");
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  ASSERT_EQ("original", window->GetProperty("filter").asString());
  CFileItem result(next + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(next, result, false));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  EXPECT_EQ(1u, window->requestedPaths.size());
  window->CancelProgress();
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncTextFilterFilterEditRevokesPreparedRefresh)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSearchResultTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.filtered.filtereditrevokespreparedrefresh/current/";
  const std::string next = "plugin://test.filtered.filtereditrevokespreparedrefresh/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  window->FilterForTest("original");
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  ASSERT_EQ("original", window->GetProperty("filter").asString());
  CGUIMessage refresh(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
  window->OnMessage(refresh);
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ("original", window->GetProperty("filter").asString());
  EXPECT_EQ(1u, window->requestedPaths.size());
  window->backend->finish.Set();
  work();
  window->FilterForTest("different");
  const auto filtered = window->PublishedLabels();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(filtered, window->PublishedLabels());
  EXPECT_EQ("different", window->GetProperty("filter").asString());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncHistoryResetFinalizationFailurePreservesHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CHistoryResetTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.history.previous/finalize-failure/";
  const std::string next = window->rootPath + "finalize-failure/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto previousHistory = window->HistoryAt(1);
  CGUIMessage reset(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE, 1);
  reset.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(reset));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->finalizeSuccess = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(next), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncHistoryResetAcquisitionFailurePreservesHistory)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CHistoryResetTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.history.previous/acquire-failure/";
  const std::string next = window->rootPath + "acquire-failure/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto previousHistory = window->HistoryAt(1);
  CGUIMessage reset(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE, 1);
  reset.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(reset));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  // Interactive requirements may authorize one retry, with the same request.
  if (auto retry = window->TakeWork())
  {
    retry();
    manager.DispatchThreadMessages();
  }
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(next), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncHistoryResetCancelledBeforeWorkerSkipsTarget)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CHistoryResetTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.async.history.previous/queued-cancel/";
  const std::string next = window->rootPath + "queued-cancel/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto previousHistory = window->HistoryAt(1);
  CGUIMessage reset(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE, 1);
  reset.SetStringParam(next);
  EXPECT_TRUE(window->OnMessage(reset));
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->CancelProgress();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(0, window->backend->calls.load());
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(current, window->HistoryAt());
  EXPECT_EQ(previousHistory, window->HistoryAt(1));
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(next), cached, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, AsyncForegroundCompletionCannotTransferToReplacementRegistration)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* original = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(original));
  const std::string older = "plugin://test.async.foreground.registration.old/";
  const std::string newer = "plugin://test.async.foreground.registration.new/";
  g_directoryCache.ClearDirectory(CURL(older));
  g_directoryCache.ClearDirectory(CURL(newer));
  ASSERT_TRUE(original->UpdatePath("memory://original/"));
  ASSERT_TRUE(original->Admit(older));
  auto oldWork = original->TakeWork();
  ASSERT_TRUE(oldWork);
  original->backend->finish.Set();
  oldWork();
  const int id = original->GetID();
  manager.Remove(id);
  auto* replacement = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(replacement));
  ASSERT_TRUE(replacement->UpdatePath("memory://replacement/"));
  ASSERT_TRUE(replacement->Admit(newer));
  auto newWork = replacement->TakeWork();
  ASSERT_TRUE(newWork);
  manager.DispatchThreadMessages();
  EXPECT_EQ("memory://replacement/", replacement->PublishedPath());
  EXPECT_EQ(0, replacement->publications);
  replacement->backend->finish.Set();
  newWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ(newer, replacement->PublishedPath());
  EXPECT_EQ(1, replacement->publications);
  CFileItemList oldCache;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(older), oldCache, true));
  manager.Remove(id);
  g_directoryCache.ClearDirectory(CURL(older));
  g_directoryCache.ClearDirectory(CURL(newer));
}

TEST(TestGUIMediaWindow, AsyncForegroundShutdownRejectsQueuedPreparation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CAsyncForegroundTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.async.foreground.shutdown/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath("memory://original/"));
  ASSERT_TRUE(window->Admit(path));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  auto backend = window->backend;
  CGUIMediaWindow::CancelOutstandingDirectoryPreparation();
  backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(0, backend->calls.load());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ("memory://original/", window->PublishedPath());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, SeasonContinuationSearchPublishesOnlyFinalEpisodes)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSeasonContinuationTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.season-continuation.previous/987654391/";
  window->seasonPath = "videodb://tvshows/titles/987654391/";
  window->episodePath = window->seasonPath + "-2/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  CFileItem result(window->episodePath + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(window->seasonPath, result, true));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_TRUE(window->cancel);
  CFileItemList cache;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), cache, true));
  auto continuation = window->TakeWork();
  ASSERT_TRUE(continuation);
  const auto selected = result.GetPath();
  result.SetPath("plugin://test.changed-selection/");
  continuation();
  // A duplicated completion for phase one must not accept phase two's result.
  CGUIMessage stale(GUI_MSG_MEDIA_WINDOW_NAVIGATION_READY, window->GetID(), 0, 1, 0,
                    window->progressToken);
  window->OnMessage(stale);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(0, window->publications);
  manager.DispatchThreadMessages();
  EXPECT_EQ(window->episodePath, window->PublishedPath());
  EXPECT_EQ((std::vector<std::string>{window->episodePath}), window->finalizedPaths);
  EXPECT_EQ((std::vector<std::string>{selected}), window->selections);
  EXPECT_EQ((std::vector<std::string>{window->episodePath}), window->selectionListings);
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ(2, window->backend->calls.load());
  EXPECT_FALSE(window->cancel);
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), cache, true));
  EXPECT_TRUE(g_directoryCache.GetDirectory(CURL(window->episodePath), cache, true));
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous directory retrieval.
  EXPECT_FALSE(window->TakeWork());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  manager.Remove(window->GetID());
}

TEST(TestGUIMediaWindow, SeasonContinuationOrdinaryFolderUsesSameAdmission)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSeasonContinuationTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.season-continuation.previous/987654392/";
  window->seasonPath = "videodb://tvshows/titles/987654392/";
  window->episodePath = window->seasonPath + "-2/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  ASSERT_TRUE(window->AdmitSeason());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_TRUE(window->cancel);
  CFileItemList cache;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), cache, true));
  auto continuation = window->TakeWork();
  ASSERT_TRUE(continuation);
  continuation();
  manager.DispatchThreadMessages();
  EXPECT_EQ(window->episodePath, window->PublishedPath());
  EXPECT_EQ((std::vector<std::string>{window->episodePath}), window->finalizedPaths);
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ(2, window->backend->calls.load());
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous directory retrieval.
  EXPECT_FALSE(window->TakeWork());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  manager.Remove(window->GetID());
}

TEST(TestGUIMediaWindow, SeasonContinuationCancelRejectsLateEpisodeResult)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSeasonContinuationTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.season-continuation.previous/987654393/";
  window->seasonPath = "videodb://tvshows/titles/987654393/";
  window->episodePath = window->seasonPath + "-2/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  CFileItem result(window->episodePath + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(window->seasonPath, result, true));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_TRUE(window->cancel);
  CFileItemList cache;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), cache, true));
  auto continuation = window->TakeWork();
  ASSERT_TRUE(continuation);
  continuation();
  window->CancelProgress();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList unpublished;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), unpublished, true));
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->episodePath), unpublished, true));
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous directory retrieval.
  EXPECT_FALSE(window->TakeWork());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  manager.Remove(window->GetID());
}

TEST(TestGUIMediaWindow, SeasonContinuationFailedEpisodesRetainListing)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSeasonContinuationTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.season-continuation.previous/987654394/";
  window->seasonPath = "videodb://tvshows/titles/987654394/";
  window->episodePath = window->seasonPath + "-2/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  CFileItem result(window->episodePath + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(window->seasonPath, result, true));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_TRUE(window->cancel);
  CFileItemList cache;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), cache, true));
  auto continuation = window->TakeWork();
  ASSERT_TRUE(continuation);
  window->backend->succeed = false;
  continuation();
  manager.DispatchThreadMessages();
  if (auto retry = window->TakeWork())
  {
    retry();
    manager.DispatchThreadMessages();
  }
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList unpublished;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), unpublished, true));
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->episodePath), unpublished, true));
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous directory retrieval.
  EXPECT_FALSE(window->TakeWork());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  manager.Remove(window->GetID());
}

TEST(TestGUIMediaWindow, SeasonContinuationFilterEditRevokesContinuation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSeasonContinuationTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.season-continuation.previous/987654395/";
  window->seasonPath = "videodb://tvshows/titles/987654395/";
  window->episodePath = window->seasonPath + "-2/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  CFileItem result(window->episodePath + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(window->seasonPath, result, true));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_TRUE(window->cancel);
  CFileItemList cache;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), cache, true));
  auto continuation = window->TakeWork();
  ASSERT_TRUE(continuation);
  window->FilterForTest("original");
  continuation();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList unpublished;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), unpublished, true));
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->episodePath), unpublished, true));
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous directory retrieval.
  EXPECT_FALSE(window->TakeWork());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  manager.Remove(window->GetID());
}

TEST(TestGUIMediaWindow, SeasonContinuationRejectsRepeatedContinuation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSeasonContinuationTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.season-continuation.previous/987654396/";
  window->seasonPath = "videodb://tvshows/titles/987654396/";
  window->episodePath = window->seasonPath + "-2/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  CFileItem result(window->episodePath + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(window->seasonPath, result, true));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_TRUE(window->cancel);
  CFileItemList cache;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), cache, true));
  auto continuation = window->TakeWork();
  ASSERT_TRUE(continuation);
  window->repeatContinuation = true;
  continuation();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList unpublished;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), unpublished, true));
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->episodePath), unpublished, true));
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous directory retrieval.
  EXPECT_FALSE(window->TakeWork());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  manager.Remove(window->GetID());
}

TEST(TestGUIMediaWindow, SeasonContinuationQueueFailureRetainsListing)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CSeasonContinuationTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.season-continuation.previous/987654397/";
  window->seasonPath = "videodb://tvshows/titles/987654397/";
  window->episodePath = window->seasonPath + "-2/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  const auto history = window->HistoryAt();
  CFileItem result(window->episodePath + "refreshed", false);
  ASSERT_TRUE(window->AdmitSearch(window->seasonPath, result, true));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->backend->finish.Set();
  window->rejectContinuationQueue = true;
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(history, window->HistoryAt());
  EXPECT_TRUE(window->finalizedPaths.empty());
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_FALSE(window->cancel);
  CFileItemList unpublished;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->seasonPath), unpublished, true));
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(window->episodePath), unpublished, true));
  EXPECT_EQ(1u, window->requestedPaths.size()); // No synchronous directory retrieval.
  EXPECT_FALSE(window->TakeWork());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(window->seasonPath));
  g_directoryCache.ClearDirectory(CURL(window->episodePath));
  manager.Remove(window->GetID());
}

TEST(TestGUIMediaWindow, SeasonContinuationLegacyAcquiresBeforeFinalization)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CLegacySeasonContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  window->fetch = [&](const std::string& path, CFileItemList& items)
  {
    EXPECT_TRUE(window->finalizedPaths.empty());
    items.SetPath(path);
    items.Add(std::make_shared<CFileItem>("retrieved"));
    return true;
  };
  CFileItemList items;
  EXPECT_TRUE(window->GetDirectory(window->seasonPath, items));
  EXPECT_EQ((std::vector<std::string>{window->seasonPath, window->episodePath}),
            window->requestedPaths);
  EXPECT_EQ((std::vector<std::string>{window->episodePath}), window->finalizedPaths);
  EXPECT_EQ(window->episodePath, items.GetPath());
  manager.Remove(window->GetID());
}

TEST(TestGUIMediaWindow, SeasonContinuationPolicyPreservesSettingsAndSpecials)
{
  const std::string path = "videodb://tvshows/titles/987654398/";
  CFileItemList items(path);
  const auto add = [&](int season, int unwatched)
  {
    auto item = std::make_shared<CFileItem>(path + std::to_string(season) + "/", true);
    item->GetVideoInfoTag()->m_iSeason = season;
    item->SetProperty("unwatchedepisodes", unwatched);
    items.Add(item);
  };
  const auto flatten = [&](int setting, WatchedMode mode = WatchedMode::ALL)
  { return CSeasonFlatteningTestPolicy::SeasonFlatteningPath(items, setting, mode); };
  add(1, 1);
  add(-1, 1); // All seasons is not an actual season.
  EXPECT_FALSE(flatten(0));
  const auto target = flatten(1);
  ASSERT_TRUE(target);
  EXPECT_EQ(path + "-2/", CURL(*target).GetWithoutOptions());
  EXPECT_TRUE(CURL(*target).HasOption("tvshowid"));
  items.ClearItems();
  add(0, 1);
  add(1, 1);
  add(-1, 2);
  EXPECT_EQ(target, flatten(1));
  items.ClearItems();
  add(1, 1);
  add(2, 0);
  add(-1, 1);
  EXPECT_FALSE(flatten(1));
  EXPECT_EQ(target, flatten(2));
  EXPECT_EQ(target, flatten(1, WatchedMode::UNWATCHED));
  items.ClearItems();
  add(1, 1);
  add(2, 1);
  add(-1, 2);
  EXPECT_FALSE(flatten(1, WatchedMode::UNWATCHED));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationPublishesOnlyAfterPrivateQuery)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  ASSERT_TRUE(window->AdmitFolder(inherited));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  EXPECT_TRUE(window->queries->calls.empty());
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->finalizedPath);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  CFileItemList before;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(targetPath), before, true));
  filterWork();
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(originalPath, window->PublishedPath());
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->PublishedPath());
  EXPECT_EQ((std::vector<std::string>{"second"}), window->PublishedLabels());
  EXPECT_EQ(original, window->UnfilteredLabels());
  EXPECT_EQ(2u, window->PublishedFilter());
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath, targetPath}), window->acceptedPaths);
  EXPECT_EQ(1, window->finalizations);
  EXPECT_FALSE(window->cancel);
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  CFileItemList after;
  EXPECT_TRUE(g_directoryCache.GetDirectory(CURL(targetPath), after, true));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationFailureRetainsListingHistoryAndCache)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  ASSERT_TRUE(window->AdmitFolder(inherited));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  EXPECT_TRUE(window->queries->calls.empty());
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->finalizedPath);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  window->queries->success = false;
  filterWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  CFileItemList before;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(targetPath), before, true));
  EXPECT_FALSE(window->cancel);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationCancelBeforeQuerySkipsExecution)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  ASSERT_TRUE(window->AdmitFolder(inherited));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  EXPECT_TRUE(window->queries->calls.empty());
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->finalizedPath);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  window->CancelProgress();
  manager.DispatchThreadMessages();
  filterWork();
  manager.DispatchThreadMessages();
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationCancelDuringQueryRejectsLateSuccess)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  ASSERT_TRUE(window->AdmitFolder(inherited));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  EXPECT_TRUE(window->queries->calls.empty());
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->finalizedPath);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  window->queries->duringQuery = [&] { window->CancelProgress(); };
  filterWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationEmptySuccessIsAccepted)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  ASSERT_TRUE(window->AdmitFolder(inherited));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  EXPECT_TRUE(window->queries->calls.empty());
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->finalizedPath);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  window->queries->empty = true;
  filterWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->PublishedPath());
  EXPECT_EQ(original, window->UnfilteredLabels());
  EXPECT_EQ(2u, window->PublishedFilter());
  const auto published = window->PublishedLabels();
  EXPECT_EQ(published.end(), std::find(published.begin(), published.end(), "original"));
  EXPECT_EQ(published.end(), std::find(published.begin(), published.end(), "second"));
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath, targetPath}), window->acceptedPaths);
  EXPECT_FALSE(window->cancel);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationQueueFailureDoesNotFallBackToOwnerQuery)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  ASSERT_TRUE(window->AdmitFolder(inherited));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  window->queueSuccess = false;
  manager.DispatchThreadMessages();
  EXPECT_FALSE(window->TakeWork());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_FALSE(window->cancel);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationDestinationMetadataUsesSameContinuation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  const std::string pluginPath = "plugin://test.inherited-filter.metadata/";
  g_directoryCache.ClearDirectory(CURL(pluginPath));
  window->metadataFilter = inherited;
  ASSERT_TRUE(window->Admit(pluginPath));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  manager.DispatchThreadMessages();
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  window->queries->success = false;
  filterWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  g_directoryCache.ClearDirectory(CURL(pluginPath));
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationFilteredSearchOwnsSelectionUntilAcceptance)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  CFileItem selection(targetPath + "second", false);
  ASSERT_TRUE(window->AdmitSearch(inherited, selection));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  manager.DispatchThreadMessages();
  EXPECT_TRUE(window->selections.empty());
  EXPECT_TRUE(window->queries->calls.empty());
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  filterWork();
  EXPECT_TRUE(window->selections.empty());
  EXPECT_EQ(originalPath, window->PublishedPath());
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->PublishedPath());
  EXPECT_EQ((std::vector<std::string>{"second"}), window->PublishedLabels());
  EXPECT_EQ(original, window->UnfilteredLabels());
  EXPECT_EQ(2u, window->PublishedFilter());
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath, targetPath}), window->acceptedPaths);
  EXPECT_EQ(1, window->finalizations);
  EXPECT_FALSE(window->cancel);
  EXPECT_EQ((std::vector<std::string>{selection.GetPath()}), window->selections);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationFilteredParentRetainsHistoryUntilAcceptance)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  const auto grandparent = std::string("videodb://movies/genres/");
  window->SetParentHistory(grandparent, targetPath, inherited, originalPath);
  // Model the active filter URL without a synchronous query on the child.
  window->SetFilterPathForTest(window->InheritedPath(originalPath, 2));
  const auto childHistory = window->HistoryAt();
  ASSERT_TRUE(window->NavigateParent());
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  manager.DispatchThreadMessages();
  EXPECT_EQ(childHistory, window->HistoryAt());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(originalPath, window->PublishedPath());
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  filterWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->PublishedPath());
  EXPECT_EQ((std::vector<std::string>{"second"}), window->PublishedLabels());
  EXPECT_EQ(original, window->UnfilteredLabels());
  EXPECT_EQ(2u, window->PublishedFilter());
  EXPECT_EQ(1, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath, targetPath}), window->acceptedPaths);
  EXPECT_EQ(1, window->finalizations);
  EXPECT_FALSE(window->cancel);
  EXPECT_EQ(targetPath, window->HistoryAt());
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationFilterEditRevokesPreparedResult)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  ASSERT_TRUE(window->AdmitFolder(inherited));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  EXPECT_TRUE(window->queries->calls.empty());
  manager.DispatchThreadMessages();
  EXPECT_EQ(targetPath, window->finalizedPath);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  window->FilterForTest("original");
  filterWork();
  manager.DispatchThreadMessages();
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ((std::vector<std::string>{"original"}), window->PublishedLabels());
  EXPECT_EQ(0, window->publications);
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationMalformedFilterRejectsBeforeQuery)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  CURL invalid(targetPath);
  invalid.SetOption("filter", "not-json");
  ASSERT_TRUE(window->AdmitFolder(invalid.Get()));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  manager.DispatchThreadMessages();
  EXPECT_FALSE(window->TakeWork());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(originalFilter, window->FilterPath());
  EXPECT_EQ((std::vector<std::string>{originalPath}), window->acceptedPaths);
  EXPECT_FALSE(window->cancel);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedFilterContinuationFailedChildPreservesFilteredOrigin)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CInheritedFilterContinuationTestWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/56789/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  g_directoryCache.ClearDirectory(CURL(targetPath));
  ASSERT_TRUE(window->UpdatePath(originalPath));
  [[maybe_unused]] const auto original = window->PublishedLabels();
  [[maybe_unused]] const auto originalHistory = window->HistoryAt();
  [[maybe_unused]] const auto originalFilter = window->FilterPath();
  const auto filteredOrigin = window->InheritedPath(originalPath, 1);
  ASSERT_TRUE(window->UpdatePath(filteredOrigin));
  // The test query writes a simplified URL. Restore a real encoded filter so
  // the forward admission exercises the production inherited-origin contract.
  window->SetFilterPathForTest(filteredOrigin);
  const auto filteredLabels = window->PublishedLabels();
  const auto originHistory = window->HistoryFilterAt();
  const auto originPathHistory = window->HistoryAt();
  window->queries->calls.clear();
  ASSERT_TRUE(window->AdmitFolder(inherited));
  auto retrieval = window->TakeWork();
  ASSERT_TRUE(retrieval);
  window->backend->finish.Set();
  retrieval();
  manager.DispatchThreadMessages();
  EXPECT_EQ(originHistory, window->HistoryFilterAt());
  EXPECT_EQ(originPathHistory, window->HistoryAt());
  EXPECT_EQ(filteredLabels, window->PublishedLabels());
  auto filterWork = window->TakeWork();
  ASSERT_TRUE(filterWork);
  window->queries->success = false;
  filterWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(filteredLabels, window->PublishedLabels());
  EXPECT_EQ(filteredOrigin, window->FilterPath());
  EXPECT_EQ(originHistory, window->HistoryFilterAt());
  EXPECT_EQ(originPathHistory, window->HistoryAt());
  EXPECT_EQ(1u, window->PublishedFilter());
  EXPECT_EQ(0, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(targetPath));
}

TEST(TestGUIMediaWindow, InheritedDirectoryFilterFailureRetainsPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/1/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  ASSERT_TRUE(window->UpdatePath(originalPath));
  const auto original = window->PublishedLabels();
  const auto originalUnfiltered = window->UnfilteredLabels();
  const auto originalFilterPath = window->FilterPath();
  const auto originalHistory = window->HistoryAt();
  ASSERT_EQ(2u, original.size());
  window->queries->success = false;
  EXPECT_FALSE(window->UpdatePath(inherited));
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalUnfiltered, window->UnfilteredLabels());
  EXPECT_EQ(originalFilterPath, window->FilterPath());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(0u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, InheritedDirectoryFilterSuccessQueriesBeforePublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/1/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  ASSERT_TRUE(window->UpdatePath(originalPath));
  const auto original = window->PublishedLabels();
  const auto originalUnfiltered = window->UnfilteredLabels();
  const auto originalFilterPath = window->FilterPath();
  const auto originalHistory = window->HistoryAt();
  ASSERT_EQ(2u, original.size());
  window->queries->duringQuery = [&]
  {
    EXPECT_EQ(originalPath, window->PublishedPath());
    EXPECT_EQ(original, window->PublishedLabels());
    EXPECT_EQ(originalUnfiltered, window->UnfilteredLabels());
    EXPECT_EQ(originalFilterPath, window->FilterPath());
    EXPECT_EQ(originalHistory, window->HistoryAt());
    EXPECT_EQ(0u, window->PublishedFilter());
  };
  ASSERT_TRUE(window->UpdatePath(inherited));
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(targetPath, window->PublishedPath());
  EXPECT_EQ((std::vector<std::string>{"second"}), window->PublishedLabels());
  EXPECT_EQ(originalUnfiltered, window->UnfilteredLabels());
  EXPECT_EQ(targetPath + "?filter=2", window->FilterPath());
  EXPECT_EQ(2u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, InheritedDirectoryFilterEmptySuccessIsNotFailure)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/1/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  ASSERT_TRUE(window->UpdatePath(originalPath));
  const auto original = window->PublishedLabels();
  const auto originalUnfiltered = window->UnfilteredLabels();
  const auto originalFilterPath = window->FilterPath();
  const auto originalHistory = window->HistoryAt();
  ASSERT_EQ(2u, original.size());
  window->queries->empty = true;
  ASSERT_TRUE(window->UpdatePath(inherited));
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(targetPath, window->PublishedPath());
  EXPECT_EQ(2u, window->PublishedFilter());
  EXPECT_EQ(originalUnfiltered, window->UnfilteredLabels());
  const auto published = window->PublishedLabels();
  EXPECT_EQ(published.end(), std::find(published.begin(), published.end(), "original"));
  EXPECT_EQ(published.end(), std::find(published.begin(), published.end(), "second"));
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, InheritedDirectoryFilterSupersessionRejectsPreparedResult)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/1/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  ASSERT_TRUE(window->UpdatePath(originalPath));
  const auto original = window->PublishedLabels();
  const auto originalUnfiltered = window->UnfilteredLabels();
  const auto originalFilterPath = window->FilterPath();
  const auto originalHistory = window->HistoryAt();
  ASSERT_EQ(2u, original.size());
  const std::string replacement = "videodb://movies/years/2026/";
  window->queries->duringQuery = [&] { EXPECT_TRUE(window->UpdatePath(replacement)); };
  EXPECT_FALSE(window->UpdatePath(inherited));
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(replacement, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(replacement, window->FilterPath());
  EXPECT_EQ(0u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, InheritedDirectoryFilterMalformedRuleRetainsPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/1/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  ASSERT_TRUE(window->UpdatePath(originalPath));
  const auto original = window->PublishedLabels();
  const auto originalUnfiltered = window->UnfilteredLabels();
  const auto originalFilterPath = window->FilterPath();
  const auto originalHistory = window->HistoryAt();
  ASSERT_EQ(2u, original.size());
  CURL invalid(targetPath);
  invalid.SetOption("filter", "not-json");
  EXPECT_FALSE(window->UpdatePath(invalid.Get()));
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalUnfiltered, window->UnfilteredLabels());
  EXPECT_EQ(originalFilterPath, window->FilterPath());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(0u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, InheritedDirectoryFilterDestinationMetadataFilterFailureRetainsPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string originalPath = "videodb://movies/titles/";
  const std::string targetPath = "videodb://movies/genres/1/";
  const auto inherited = window->InheritedPath(targetPath, 2);
  ASSERT_FALSE(inherited.empty());
  ASSERT_TRUE(window->UpdatePath(originalPath));
  const auto original = window->PublishedLabels();
  const auto originalUnfiltered = window->UnfilteredLabels();
  const auto originalFilterPath = window->FilterPath();
  const auto originalHistory = window->HistoryAt();
  ASSERT_EQ(2u, original.size());
  auto fetch = window->fetch;
  window->fetch = [fetch, inherited](const std::string& path, CFileItemList& items)
  {
    if (!fetch(path, items))
      return false;
    items.SetProperty("path.db", inherited);
    return true;
  };
  window->queries->success = false;
  EXPECT_FALSE(window->UpdatePath(targetPath));
  EXPECT_EQ((std::vector<unsigned int>{2}), window->queries->calls);
  EXPECT_EQ(originalPath, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(originalUnfiltered, window->UnfilteredLabels());
  EXPECT_EQ(originalFilterPath, window->FilterPath());
  EXPECT_EQ(originalHistory, window->HistoryAt());
  EXPECT_EQ(0u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationPublishesOnlyAtAcceptance)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  ASSERT_TRUE(window->Edit(1));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  work();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  manager.DispatchThreadMessages();
  EXPECT_EQ((std::vector<std::string>{"original"}), window->PublishedLabels());
  EXPECT_EQ(1u, window->PublishedFilter());
  EXPECT_EQ(path + "?filter=1", window->FilterPath());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationFailureRetainsPublishedFilter)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  ASSERT_TRUE(window->Edit(1));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  work();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  manager.DispatchThreadMessages();
  EXPECT_EQ((std::vector<std::string>{"original"}), window->PublishedLabels());
  EXPECT_EQ(1u, window->PublishedFilter());
  EXPECT_EQ(path + "?filter=1", window->FilterPath());
  const auto accepted = window->PublishedLabels();
  const auto acceptedPath = window->FilterPath();
  window->queries->success = false;
  ASSERT_TRUE(window->Edit(2));
  work = window->TakeWork();
  ASSERT_TRUE(work);
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(accepted, window->PublishedLabels());
  EXPECT_EQ(acceptedPath, window->FilterPath());
  EXPECT_EQ(1u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationCoalescesLatestDraft)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  ASSERT_TRUE(window->Edit(1));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  ASSERT_TRUE(window->Edit(2));
  ASSERT_TRUE(window->Edit(3));
  EXPECT_FALSE(window->TakeWork());
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  EXPECT_EQ((std::vector<unsigned int>{1}), window->queries->calls);
  work = window->TakeWork();
  ASSERT_TRUE(work);
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ((std::vector<unsigned int>{1, 3}), window->queries->calls);
  EXPECT_EQ((std::vector<std::string>{"second"}), window->PublishedLabels());
  EXPECT_EQ(3u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationNavigationRevokesPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  ASSERT_TRUE(window->Edit(1));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  const std::string next = "plugin://test.advanced-filter-next/";
  ASSERT_TRUE(window->UpdatePath(next));
  const auto nextItems = window->PublishedLabels();
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_EQ(nextItems, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  EXPECT_FALSE(window->TakeWork());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationTextEditRevokesPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  ASSERT_TRUE(window->Edit(1));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  window->FilterForTest("second");
  const auto textFiltered = window->PublishedLabels();
  ASSERT_EQ((std::vector<std::string>{"second"}), textFiltered);
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(textFiltered, window->PublishedLabels());
  EXPECT_EQ("second", window->GetProperty("filter").asString());
  EXPECT_EQ(0u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationEmptySuccessPublishes)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  window->queries->empty = true;
  ASSERT_TRUE(window->Edit(1));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  work();
  manager.DispatchThreadMessages();
  const auto labels = window->PublishedLabels();
  EXPECT_EQ(labels.end(), std::find(labels.begin(), labels.end(), "original"));
  EXPECT_EQ(labels.end(), std::find(labels.begin(), labels.end(), "second"));
  EXPECT_EQ(1u, window->PublishedFilter());
  EXPECT_EQ(path + "?filter=1", window->FilterPath());
  EXPECT_TRUE(window->IsFiltered());
  window->queries->empty = false;
  ASSERT_TRUE(window->Edit(0));
  work = window->TakeWork();
  ASSERT_TRUE(work);
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(path, window->FilterPath());
  EXPECT_FALSE(window->IsFiltered());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationQueueFailureRetainsListing)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  window->queueSuccess = false;
  EXPECT_TRUE(window->Edit(1));
  EXPECT_FALSE(window->TakeWork());
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  window->queueSuccess = true;
  ASSERT_TRUE(window->Edit(2));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(2u, window->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationLegacyFailureRetainsListing)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  ASSERT_TRUE(window->Edit(1));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_TRUE(window->queries->calls.empty());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  work();
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(0u, window->PublishedFilter());
  manager.DispatchThreadMessages();
  EXPECT_EQ((std::vector<std::string>{"original"}), window->PublishedLabels());
  EXPECT_EQ(1u, window->PublishedFilter());
  EXPECT_EQ(path + "?filter=1", window->FilterPath());
  const auto accepted = window->PublishedLabels();
  const auto acceptedPath = window->FilterPath();
  window->queries->success = false;
  window->FilterForTest("second");
  EXPECT_EQ(accepted, window->PublishedLabels());
  EXPECT_EQ(acceptedPath, window->FilterPath());
  EXPECT_EQ(1u, window->PublishedFilter());
  EXPECT_TRUE(window->GetProperty("filter").asString().empty());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AdvancedFilterPreparationSameIdReplacementRejectsOldCompletion)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.advanced-filter/";
  ASSERT_TRUE(window->UpdatePath(path));
  const auto original = window->PublishedLabels();
  ASSERT_EQ(2u, original.size());
  ASSERT_TRUE(window->Edit(1));
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  manager.Remove(id);
  auto* replacement = new CAdvancedFilterTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(replacement));
  ASSERT_TRUE(replacement->UpdatePath(path));
  ASSERT_TRUE(replacement->Edit(2));
  auto replacementWork = replacement->TakeWork();
  ASSERT_TRUE(replacementWork);
  work();
  manager.DispatchThreadMessages();
  EXPECT_EQ(original, replacement->PublishedLabels());
  EXPECT_EQ(0u, replacement->PublishedFilter());
  replacementWork();
  manager.DispatchThreadMessages();
  EXPECT_EQ(2u, replacement->PublishedFilter());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, RetainedTextFilterRefreshAccepts)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CIndependentRefreshTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.retained.textfilter.accepts/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  window->FilterForTest("re");
  const auto retained = window->PublishedLabels();
  const auto filterPath = window->FilterPathForTest();
  ASSERT_EQ("re", window->GetProperty("filter").asString());
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(filterPath, window->FilterPathForTest());
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_EQ("re", window->GetProperty("filter").asString());
  manager.DispatchThreadMessages();
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(retained, window->PublishedLabels());
  window->backend->finish.Set();
  work();
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ("re", window->GetProperty("filter").asString());
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ((std::vector<std::string>{"refreshed"}), window->PublishedLabels());
  EXPECT_EQ("re", window->GetProperty("filter").asString());
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, RetainedTextFilterRefreshFailure)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CIndependentRefreshTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.retained.textfilter.failure/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  window->FilterForTest("re");
  const auto retained = window->PublishedLabels();
  const auto filterPath = window->FilterPathForTest();
  ASSERT_EQ("re", window->GetProperty("filter").asString());
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(filterPath, window->FilterPathForTest());
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_EQ("re", window->GetProperty("filter").asString());
  manager.DispatchThreadMessages();
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(retained, window->PublishedLabels());
  window->backend->succeed = false;
  window->backend->finish.Set();
  work();
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ("re", window->GetProperty("filter").asString());
  manager.DispatchThreadMessages();
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ("re", window->GetProperty("filter").asString());
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, RetainedTextFilterRefreshFilterEdit)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CIndependentRefreshTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.retained.textfilter.filteredit/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  window->FilterForTest("re");
  const auto retained = window->PublishedLabels();
  const auto filterPath = window->FilterPathForTest();
  ASSERT_EQ("re", window->GetProperty("filter").asString());
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(filterPath, window->FilterPathForTest());
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_EQ("re", window->GetProperty("filter").asString());
  manager.DispatchThreadMessages();
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(retained, window->PublishedLabels());
  window->backend->finish.Set();
  work();
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ("re", window->GetProperty("filter").asString());
  window->FilterForTest("retained");
  const auto edited = window->PublishedLabels();
  manager.DispatchThreadMessages();
  EXPECT_EQ(0, window->finalizations);
  EXPECT_EQ(edited, window->PublishedLabels());
  EXPECT_EQ("retained", window->GetProperty("filter").asString());
  CFileItemList cached;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), cached, true));
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(1u, window->requestedPaths.size());
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, ContextMenuMessageAdmitsPluginRedirect)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CContextMenuBuiltinTestReceiver receiver;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto messenger = CServiceBroker::GetAppMessenger();
  messenger->SetGUIThread(CThread::GetCurrentThreadId());
  messenger->RegisterReceiver(&receiver);
  auto* window = new CSearchResultTestMediaWindow(WINDOW_VIDEO_NAV);
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.contextmenu.admitspluginredirect/current/";
  const std::string next = "plugin://test.contextmenu.admitspluginredirect/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  ASSERT_TRUE(window->BackgroundLoadForTest());
  const std::string command = "Container.Update(" + next + ")";
  receiver.execute = [&](const std::string& action)
  {
    EXPECT_EQ(command, action);
    EXPECT_FALSE(window->BackgroundLoadForTest());
    CGUIMessage update(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
    update.SetStringParam(next);
    window->OnMessage(update);
  };
  window->ExecuteContextAction(command);
  EXPECT_EQ(1, receiver.calls);
  EXPECT_TRUE(window->BackgroundLoadForTest());
  auto work = window->TakeWork();
  ASSERT_TRUE(work);
  EXPECT_EQ(current, window->PublishedPath());
  EXPECT_EQ(original, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  window->backend->finish.Set();
  work();
  EXPECT_EQ(current, window->PublishedPath());
  manager.DispatchThreadMessages();
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_EQ(1, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, ContextMenuMessageKeepsLegacyNonPluginContract)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CContextMenuBuiltinTestReceiver receiver;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto messenger = CServiceBroker::GetAppMessenger();
  messenger->SetGUIThread(CThread::GetCurrentThreadId());
  messenger->RegisterReceiver(&receiver);
  auto* window = new CSearchResultTestMediaWindow(WINDOW_VIDEO_NAV);
  ASSERT_TRUE(manager.Add(window));
  const std::string current = "plugin://test.contextmenu.keepslegacynonplugincontract/current/";
  const std::string next = "memory://test.contextmenu/next/";
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
  ASSERT_TRUE(window->UpdatePath(current));
  const auto original = window->PublishedLabels();
  ASSERT_TRUE(window->BackgroundLoadForTest());
  const std::string command = "Container.Update(" + next + ")";
  receiver.execute = [&](const std::string& action)
  {
    EXPECT_EQ(command, action);
    EXPECT_FALSE(window->BackgroundLoadForTest());
    CGUIMessage update(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_UPDATE);
    update.SetStringParam(next);
    window->OnMessage(update);
  };
  window->ExecuteContextAction(command);
  EXPECT_EQ(1, receiver.calls);
  EXPECT_TRUE(window->BackgroundLoadForTest());
  EXPECT_FALSE(window->TakeWork());
  EXPECT_EQ(next, window->PublishedPath());
  EXPECT_EQ(2u, window->requestedPaths.size());
  EXPECT_EQ(0, window->publications);
  manager.Remove(window->GetID());
  g_directoryCache.ClearDirectory(CURL(current));
  g_directoryCache.ClearDirectory(CURL(next));
}

TEST(TestGUIMediaWindow, IndependentRefreshPublishesOnlyOnOwnerCompletion)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CIndependentRefreshTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.independent.refresh.accept/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  const auto retained = window->PublishedLabels();
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  manager.DispatchThreadMessages();
  ASSERT_TRUE(window->HasWork());
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto backend = window->backend;
  auto work = window->TakeWork();
  std::thread worker(std::move(work));
  EXPECT_TRUE(backend->entered.Wait(std::chrono::seconds(5)));
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(0, window->finalizations);
  CFileItemList before;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), before, true));
  backend->finish.Set();
  worker.join();
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(0, window->finalizations);
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->finalizations);
  EXPECT_EQ((std::vector<std::string>{"refreshed"}), window->PublishedLabels());
  CFileItemList after;
  EXPECT_TRUE(g_directoryCache.GetDirectory(CURL(path), after, true));
  manager.DispatchThreadMessages();
  EXPECT_EQ(1, window->finalizations);
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, IndependentRefreshCannotPublishAfterNewNavigation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CIndependentRefreshTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.independent.refresh.cancel/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  const auto retained = window->PublishedLabels();
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  manager.DispatchThreadMessages();
  ASSERT_TRUE(window->HasWork());
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto backend = window->backend;
  auto work = window->TakeWork();
  std::thread worker(std::move(work));
  EXPECT_TRUE(backend->entered.Wait(std::chrono::seconds(5)));
  const std::string newer = "plugin://test.independent.refresh.newer/";
  EXPECT_TRUE(window->UpdatePath(newer));
  EXPECT_EQ(1, backend->cancellations.load());
  backend->finish.Set();
  worker.join();
  manager.DispatchThreadMessages();
  EXPECT_EQ(newer, window->PublishedPath());
  EXPECT_EQ(0, window->finalizations);
  CFileItemList after;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), after, true));
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, IndependentRefreshFailurePreservesListing)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CIndependentRefreshTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.independent.refresh.failure/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  const auto retained = window->PublishedLabels();
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  manager.DispatchThreadMessages();
  ASSERT_TRUE(window->HasWork());
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto backend = window->backend;
  auto work = window->TakeWork();
  backend->succeed = false;
  backend->finish.Set();
  std::thread worker(std::move(work));
  worker.join();
  manager.DispatchThreadMessages();
  EXPECT_EQ(path, window->PublishedPath());
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ(0, window->finalizations);
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, IndependentRefreshShutdownRevokesAndRejectsLateCompletion)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CIndependentRefreshTestMediaWindow;
  ASSERT_TRUE(manager.Add(window));
  const std::string path = "plugin://test.independent.refresh.shutdown/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(window->UpdatePath(path));
  const auto retained = window->PublishedLabels();
  window->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  window->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  manager.DispatchThreadMessages();
  ASSERT_TRUE(window->HasWork());
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(1u, window->requestedPaths.size());
  auto backend = window->backend;
  auto work = window->TakeWork();
  std::thread worker(std::move(work));
  EXPECT_TRUE(backend->entered.Wait(std::chrono::seconds(5)));
  CGUIMediaWindow::CancelOutstandingDirectoryPreparation();
  CGUIMediaWindow::CancelOutstandingDirectoryPreparation();
  EXPECT_EQ(1, backend->cancellations.load());
  backend->finish.Set();
  worker.join();
  manager.DispatchThreadMessages();
  EXPECT_EQ(retained, window->PublishedLabels());
  EXPECT_EQ(0, window->finalizations);
  CFileItemList after;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), after, true));
  manager.Remove(WINDOW_VIDEO_NAV);
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, IndependentRefreshCannotTransferToReplacementOrOverfillSlot)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* original = new CIndependentRefreshTestMediaWindow;
  ASSERT_TRUE(manager.Add(original));
  const std::string path = "plugin://test.independent.refresh.replacement/";
  g_directoryCache.ClearDirectory(CURL(path));
  ASSERT_TRUE(original->UpdatePath(path));
  original->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
  original->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
  manager.DispatchThreadMessages();
  ASSERT_TRUE(original->HasWork());
  auto backend = original->backend;
  auto work = original->TakeWork();
  std::thread worker(std::move(work));
  EXPECT_TRUE(backend->entered.Wait(std::chrono::seconds(5)));
  manager.Remove(WINDOW_VIDEO_NAV);
  auto* replacement = new CIndependentRefreshTestMediaWindow;
  const bool added = manager.Add(replacement);
  EXPECT_TRUE(added);
  if (added)
  {
    EXPECT_TRUE(replacement->UpdatePath(path));
    replacement->LeaveForTest(WINDOW_FULLSCREEN_VIDEO);
    replacement->ReturnForTest(WINDOW_FULLSCREEN_VIDEO);
    manager.DispatchThreadMessages();
    // Neither a second independent job nor a blocking refresh may be admitted.
    EXPECT_FALSE(replacement->HasWork());
    EXPECT_EQ(1u, replacement->requestedPaths.size());
  }
  backend->finish.Set();
  worker.join();
  manager.DispatchThreadMessages();
  if (added)
  {
    EXPECT_EQ(path, replacement->PublishedPath());
    EXPECT_EQ((std::vector<std::string>{"retained"}), replacement->PublishedLabels());
    EXPECT_EQ(0, replacement->finalizations);
    manager.Remove(WINDOW_VIDEO_NAV);
  }
  CFileItemList after;
  EXPECT_FALSE(g_directoryCache.GetDirectory(CURL(path), after, true));
  g_directoryCache.ClearDirectory(CURL(path));
}

TEST(TestGUIMediaWindow, SupersededFailureDoesNotStartObsoleteFallback)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5161;
  auto* window = new CPublicationTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));

  bool nested = false;
  window->fetch = [&](const std::string& path, CFileItemList& items)
  {
    if (path == "memory://failed/" && !nested)
    {
      nested = true;
      EXPECT_TRUE(window->UpdatePath("memory://current/"));
      return false;
    }
    items.SetPath(path);
    items.Add(CFileItemPtr(new CFileItem("current result")));
    return true;
  };

  EXPECT_FALSE(window->UpdatePath("memory://failed/"));
  EXPECT_EQ("memory://current/", window->PublishedPath());
  EXPECT_EQ(2u, window->requestedPaths.size());
  EXPECT_EQ("memory://failed/", window->requestedPaths[0]);
  EXPECT_EQ("memory://current/", window->requestedPaths[1]);
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, AuthoritativeOrdinaryFailureRetainsParentFallback)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5166;
  auto* window = new CPublicationTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  window->fetch = [&](const std::string& path, CFileItemList& items)
  {
    if (path == "memory://missing/")
      return false;
    items.SetPath(path);
    return true;
  };

  EXPECT_FALSE(window->UpdatePath("memory://missing/"));
  ASSERT_EQ(2u, window->requestedPaths.size());
  EXPECT_EQ("memory://missing/", window->requestedPaths[0]);
  EXPECT_EQ(window->GetRootPath(), window->requestedPaths[1]);
  EXPECT_EQ(window->GetRootPath(), window->PublishedPath());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, DeinitializationInvalidatesPreparedDirectoryResult)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5167;
  auto* window = new CPublicationTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  window->fetch = [&](const std::string& path, CFileItemList& items)
  {
    if (path == "memory://pending/")
      window->DeinitForTest();
    items.SetPath(path);
    return true;
  };

  EXPECT_FALSE(window->UpdatePath("memory://pending/"));
  EXPECT_EQ("?", window->PublishedPath());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, FilterMutationInvalidatesPendingDirectoryPublication)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5168;
  auto* window = new CPublicationTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  window->fetch = [&](const std::string& path, CFileItemList& items)
  {
    if (path == "memory://pending/")
      window->FilterForTest("changed");
    items.SetPath(path);
    items.Add(CFileItemPtr(new CFileItem("obsolete result")));
    return true;
  };

  EXPECT_FALSE(window->UpdatePath("memory://pending/"));
  EXPECT_EQ("?", window->PublishedPath());
  const auto labels = window->PublishedLabels();
  EXPECT_EQ(std::find(labels.begin(), labels.end(), "obsolete result"), labels.end());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, SameIdReplacementRejectsPreparedDirectoryResult)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5162;
  auto* original = new CPublicationTestMediaWindow(id);
  auto* replacement = new CPublicationTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(original));
  const std::weak_ptr<CGUIWindow> originalLifetime = manager.GetWindowShared(id);
  ASSERT_FALSE(originalLifetime.expired());
  original->fetch = [&](const std::string& path, CFileItemList& items)
  {
    manager.Remove(id);
    EXPECT_TRUE(manager.Add(replacement));
    EXPECT_FALSE(originalLifetime.expired());
    items.SetPath(path);
    items.Add(CFileItemPtr(new CFileItem("retired result")));
    return true;
  };

  EXPECT_FALSE(original->UpdatePath("memory://retired/"));
  EXPECT_TRUE(originalLifetime.expired());
  EXPECT_EQ("?", replacement->PublishedPath());
  EXPECT_TRUE(replacement->PublishedLabels().empty());
  manager.Remove(id);
}

TEST(TestGUIMediaWindow, ActivationInvalidatesDirectoryBeforeCloseContinuation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5164;
  constexpr int nextId = 5165;
  auto* window = new CPublicationTestMediaWindow(id);
  auto* nextWindow = new CTestAnimatedWindow(nextId);
  ASSERT_TRUE(manager.Add(window));
  ASSERT_TRUE(manager.Add(nextWindow));
  bool navigateAway = false;
  window->fetch = [&](const std::string& path, CFileItemList& items)
  {
    if (navigateAway && path == "memory://pending/")
      manager.ActivateWindow(nextId, {}, false, true);
    items.SetPath(path.empty() ? window->GetRootPath() : path);
    return true;
  };
  manager.ActivateWindow(id);
  ASSERT_EQ(id, manager.GetActiveWindow());
  const std::string publishedBeforeClose = window->PublishedPath();
  navigateAway = true;

  EXPECT_FALSE(window->UpdatePath("memory://pending/"));
  EXPECT_GT(window->CloseRequests(), 0u);
  EXPECT_GT(window->Deinitializations(), 0u);
  EXPECT_EQ(publishedBeforeClose, window->PublishedPath());
  manager.Remove(id);
  manager.Remove(nextId);
}

TEST(TestGUIMediaWindow, SuccessfulEmptyListingPublishesItsRequestedPath)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int id = 5163;
  auto* window = new CPublicationTestMediaWindow(id);
  ASSERT_TRUE(manager.Add(window));
  window->fetch = [](const std::string& path, CFileItemList& items)
  {
    items.SetPath(path);
    return true;
  };

  EXPECT_TRUE(window->UpdatePath(window->GetRootPath()));
  EXPECT_EQ(window->GetRootPath(), window->PublishedPath());
  manager.Remove(id);
}

TEST(TestGUIWindowFileManager, SupersededPaneResultCannotOverwriteNewerListing)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CPublicationTestFileManager();
  ASSERT_TRUE(manager.Add(window));
  bool nested = false;
  window->fetch = [&](const std::string& path, bool& cancelled)
  {
    if (path == "memory://older/" && !nested)
    {
      nested = true;
      EXPECT_TRUE(window->UpdatePane(0, "memory://newer/"));
    }
    auto items = std::make_unique<CFileItemList>();
    items->SetPath(path);
    items->Add(CFileItemPtr(new CFileItem(path == "memory://older/" ? "older" : "newer")));
    return items;
  };

  EXPECT_FALSE(window->UpdatePane(0, "memory://older/"));
  EXPECT_EQ("memory://newer/", window->PublishedPath(0));
  const auto labels = window->PublishedLabels(0);
  EXPECT_NE(std::find(labels.begin(), labels.end(), "newer"), labels.end());
  EXPECT_EQ(std::find(labels.begin(), labels.end(), "older"), labels.end());
  manager.Remove(WINDOW_FILES);
}

TEST(TestGUIWindowFileManager, CancellationDoesNotStartFallbackNavigation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CPublicationTestFileManager();
  ASSERT_TRUE(manager.Add(window));
  window->fetch = [&](const std::string&, bool& cancelled)
  {
    cancelled = true;
    return std::unique_ptr<CFileItemList>{};
  };

  EXPECT_FALSE(window->UpdatePane(0, "memory://cancelled/"));
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_EQ("?", window->PublishedPath(0));
  manager.Remove(WINDOW_FILES);
}

TEST(TestGUIDialogFileBrowser, SupersededResultCannotOverwriteNewerNavigation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CPublicationTestFileBrowser();
  const int id = window->GetID();
  ASSERT_TRUE(manager.Add(window));
  bool nested = false;
  window->fetch = [&](const std::string& path, bool& cancelled)
  {
    if (path == "memory://older/" && !nested)
    {
      nested = true;
      window->UpdatePath("memory://newer/");
    }
    auto items = std::make_unique<CFileItemList>();
    items->SetPath(path);
    items->Add(CFileItemPtr(new CFileItem(path == "memory://older/" ? "older" : "newer")));
    return items;
  };

  window->UpdatePath("memory://older/");
  EXPECT_EQ("memory://newer/", window->PublishedPath());
  const auto labels = window->PublishedLabels();
  EXPECT_NE(std::find(labels.begin(), labels.end(), "newer"), labels.end());
  EXPECT_EQ(std::find(labels.begin(), labels.end(), "older"), labels.end());
  manager.Remove(id);
}

TEST(TestGUIDialogFileBrowser, SupersededFailureDoesNotStartObsoleteFallback)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CPublicationTestFileBrowser();
  const int id = window->GetID();
  ASSERT_TRUE(manager.Add(window));
  bool nested = false;
  window->fetch = [&](const std::string& path, bool& cancelled)
  {
    if (path == "memory://failed/" && !nested)
    {
      nested = true;
      window->UpdatePath("memory://current/");
      return std::unique_ptr<CFileItemList>{};
    }
    auto items = std::make_unique<CFileItemList>();
    items->SetPath(path);
    items->Add(CFileItemPtr(new CFileItem("current")));
    return items;
  };

  window->UpdatePath("memory://failed/");
  ASSERT_EQ(2u, window->requestedPaths.size());
  EXPECT_EQ("memory://failed/", window->requestedPaths[0]);
  EXPECT_EQ("memory://current/", window->requestedPaths[1]);
  EXPECT_EQ("memory://current/", window->PublishedPath());
  manager.Remove(id);
}

TEST(TestGUIDialogFileBrowser, CancellationDoesNotStartFallbackNavigation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CPublicationTestFileBrowser();
  const int id = window->GetID();
  ASSERT_TRUE(manager.Add(window));
  window->fetch = [](const std::string&, bool& cancelled)
  {
    cancelled = true;
    return std::unique_ptr<CFileItemList>{};
  };

  window->UpdatePath("memory://cancelled/");
  EXPECT_EQ(1u, window->requestedPaths.size());
  EXPECT_TRUE(window->PublishedPath().empty());
  manager.Remove(id);
}

TEST(TestGUIWindowOnAction, DoesNotRecoverFocusBeforeInitialization)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CFocusRecoveryWindow window;
  CDirtyRegionList dirtyRegions;

  window.DoProcess(0, dirtyRegions);

  EXPECT_EQ(0, window.GetFocusRequests());
}

TEST(TestGUIWindowOnAction, RecoversFocusAfterInitialization)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CFocusRecoveryWindow window;
  CDirtyRegionList dirtyRegions;

  window.MarkInitializedForTest();
  window.DoProcess(0, dirtyRegions);

  EXPECT_EQ(1, window.GetFocusRequests());
}

TEST(TestGUIWindowTransition, ActivationDefersCloseContinuationToNormalOwnerProgression)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();

  auto* source = new CTestAnimatedWindow(5100);
  auto* target = new CTestAnimatedWindow(5101);
  ASSERT_TRUE(manager.Add(source));
  ASSERT_TRUE(manager.Add(target));
  manager.ActivateWindow(5100);
  ASSERT_EQ(manager.GetActiveWindow(), 5100);

  manager.ActivateWindow(5101);
  EXPECT_EQ(manager.GetActiveWindow(), 5100);
  EXPECT_EQ(source->CloseAnimationStarts(), 1);
  for (int i = 0; i < 4; ++i)
    manager.FrameMove(); // callback-gated: ordinary GUI/input owner work continues
  EXPECT_EQ(source->FrameMoves(), 4);
  EXPECT_TRUE(manager.OnAction(CAction(ACTION_MOVE_LEFT)));
  EXPECT_EQ(source->Actions(), 1);
  EXPECT_EQ(manager.GetActiveWindow(), 5100);

  manager.AfterRender(); // the exact close animation's legal completion point
  manager.FrameMove();
  EXPECT_EQ(manager.GetActiveWindow(), 5101);
  EXPECT_EQ(source->CloseAnimationStarts(), 1);
  EXPECT_TRUE(target->Activated());
  EXPECT_EQ(target->Initializations(), 1);
  manager.AfterRender();
  manager.FrameMove();
  EXPECT_EQ(target->Initializations(), 1);
  manager.Remove(5100);
  manager.Remove(5101);
}

TEST(TestGUIWindowDispatch, DestructionReleasesUndispatchedThreadMessages)
{
  std::weak_ptr<CFileItem> lifetime;
  {
    CGUIWindowManager manager;
    {
      auto item = std::make_shared<CFileItem>();
      lifetime = item;
      CGUIMessage message(GUI_MSG_NOTIFY_ALL, 0, 0, 0, 0, item);
      manager.SendThreadMessage(message);
    }
    EXPECT_FALSE(lifetime.expired());
  }
  EXPECT_TRUE(lifetime.expired());
}

TEST(TestGUIWindowDispatch, ResourceRetirementWaitsForTargetedCallbackExit)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* window = new CResourceRetirementWindow(5150);
  ASSERT_TRUE(manager.Add(window));
  window->SetLoaded();

  CGUIMessage message(GUI_MSG_REFRESH_TIMER, 0, 5150);
  EXPECT_TRUE(manager.SendMessage(message, 5150));
  EXPECT_TRUE(window->resourcesStillAvailableDuringCallback);
  EXPECT_FALSE(window->IsLoaded());
  manager.Remove(5150);
}

TEST(TestGUIWindowDispatch, BroadcastUsesStrongRegistrationSnapshotDuringNestedMutation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* recipient = new CNotifyTestWindow(5154);
  ASSERT_TRUE(manager.Add(recipient));
  int retiredCalls = 0;
  recipient->onNotify = [&] { ++retiredCalls; };
  const std::weak_ptr<CGUIWindow> retiredLifetime = manager.GetWindowShared(5154);
  ASSERT_FALSE(retiredLifetime.expired());
  CNotifyTestWindow* replacement = nullptr;
  bool replaced = false;
  CTestMessageTarget mutator([&]
  {
    if (replaced)
      return;
    replaced = true;
    manager.Remove(5154);
    EXPECT_FALSE(retiredLifetime.expired());
    replacement = new CNotifyTestWindow(5154);
    ASSERT_TRUE(manager.Add(replacement));
    CGUIMessage nested(GUI_MSG_NOTIFY_ALL, 0, 0);
    manager.SendMessage(nested);
  });
  manager.AddMsgTarget(&mutator);

  CGUIMessage broadcast(GUI_MSG_NOTIFY_ALL, 0, 0);
  manager.SendMessage(broadcast);
  EXPECT_EQ(retiredCalls, 0);
  EXPECT_TRUE(retiredLifetime.expired());
  ASSERT_NE(replacement, nullptr);
  // The replacement is eligible for nested dispatch only. It is not spliced
  // into the outer traversal whose original registration was retired.
  EXPECT_EQ(replacement->notifyCount, 1);
  manager.RemoveMsgTarget(&mutator);
  manager.Remove(5154);
}

TEST(TestGUIWindowDispatch, RemovedDialogRegistrationCannotReceiveOuterOrNestedContinuation)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int retiredId = 5161;
  constexpr int mutatorId = 5162;
  auto* retired = new CDispatchMutationWindow(retiredId);
  auto* mutator = new CDispatchMutationWindow(mutatorId);
  ASSERT_TRUE(manager.Add(retired));
  ASSERT_TRUE(manager.Add(mutator));
  manager.RegisterDialog(retired);
  manager.RegisterDialog(mutator);
  bool changed = false;
  mutator->onRefresh = [&]
  {
    if (changed)
      return;
    changed = true;
    manager.RemoveDialog(retiredId);
    manager.RegisterDialog(retired);
    CGUIMessage nested(GUI_MSG_REFRESH_TIMER, 0, 0);
    manager.SendMessage(nested);
  };

  CGUIMessage outer(GUI_MSG_REFRESH_TIMER, 0, 0);
  manager.SendMessage(outer);
  EXPECT_EQ(retired->calls, 1);
  EXPECT_EQ(mutator->calls, 2);
  manager.RemoveDialog(mutatorId);
  manager.RemoveDialog(retiredId);
  manager.Remove(mutatorId);
  manager.Remove(retiredId);
}

TEST(TestGUIWindowDispatch, DialogReplacementIsVisibleOnlyToNestedDispatch)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int targetId = 5165;
  constexpr int mutatorId = 5166;
  auto* retired = new CDispatchMutationWindow(targetId);
  auto* mutator = new CDispatchMutationWindow(mutatorId);
  ASSERT_TRUE(manager.Add(retired));
  int retiredCalls = 0;
  retired->onRefresh = [&] { ++retiredCalls; };
  const std::weak_ptr<CGUIWindow> retiredLifetime = manager.GetWindowShared(targetId);
  ASSERT_FALSE(retiredLifetime.expired());
  ASSERT_TRUE(manager.Add(mutator));
  manager.RegisterDialog(retired);
  manager.RegisterDialog(mutator);
  CDispatchMutationWindow* replacement = nullptr;
  bool changed = false;
  mutator->onRefresh = [&]
  {
    if (changed)
      return;
    changed = true;
    manager.Remove(targetId);
    EXPECT_FALSE(retiredLifetime.expired());
    replacement = new CDispatchMutationWindow(targetId);
    ASSERT_TRUE(manager.Add(replacement));
    manager.RegisterDialog(replacement);
    CGUIMessage nested(GUI_MSG_REFRESH_TIMER, 0, 0);
    manager.SendMessage(nested);
  };

  CGUIMessage outer(GUI_MSG_REFRESH_TIMER, 0, 0);
  manager.SendMessage(outer);
  EXPECT_EQ(retiredCalls, 0);
  EXPECT_TRUE(retiredLifetime.expired());
  ASSERT_NE(replacement, nullptr);
  EXPECT_EQ(replacement->calls, 1);
  manager.RemoveDialog(mutatorId);
  manager.Remove(mutatorId);
  manager.Remove(targetId);
}

TEST(TestGUIWindowDispatch, WindowAliasRemovalRevokesOnlyThatBroadcastRecipient)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  constexpr int primaryId = 5163;
  constexpr int aliasId = 5164;
  auto* window = new CAliasNotifyTestWindow(primaryId, aliasId);
  ASSERT_TRUE(manager.Add(window));
  bool aliasRetired = false;
  CTestMessageTarget retireAlias([&]
  {
    if (!aliasRetired)
    {
      aliasRetired = true;
      manager.Remove(aliasId);
    }
  });
  manager.AddMsgTarget(&retireAlias);

  CGUIMessage broadcast(GUI_MSG_NOTIFY_ALL, 0, 0);
  manager.SendMessage(broadcast);
  EXPECT_EQ(window->notifyCount, 1);
  manager.RemoveMsgTarget(&retireAlias);
  manager.Remove(primaryId);
}

TEST(TestGUIWindowTransition, ReplacedDestinationIsRejectedAfterCloseCallback)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();
  constexpr int sourceId = 5151;
  constexpr int destinationId = 5152;
  auto* source = new CReplaceDestinationOnCloseWindow(sourceId, manager, destinationId);
  auto* destination = new CTestAnimatedWindow(destinationId);
  ASSERT_TRUE(manager.Add(source));
  ASSERT_TRUE(manager.Add(destination));
  const auto originalDestination = manager.GetWindowIdentity(destinationId);
  manager.ActivateWindow(sourceId);
  manager.ActivateWindow(destinationId);
  for (int i = 0; i < 4; ++i)
    manager.FrameMove();
  manager.AfterRender();
  manager.FrameMove();

  EXPECT_EQ(source->deinitCalls, 1);
  EXPECT_EQ(manager.GetActiveWindow(), sourceId);
  const auto currentDestination = manager.GetWindowIdentity(destinationId);
  EXPECT_TRUE(originalDestination.owner_before(currentDestination) ||
              currentDestination.owner_before(originalDestination));
  EXPECT_FALSE(static_cast<CTestAnimatedWindow*>(manager.GetWindow(destinationId))->Activated());
  manager.Remove(sourceId);
  manager.Remove(destinationId);
}

TEST(TestApplicationEventWait, PrivateOperationAdmitsExternalCallerAndRestoresRecursiveOwners)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedAppMessengerRegistration messengerRegistration;
  g_application.LockFrameMoveGuard();
  g_application.LockFrameMoveGuard();
  CEvent admitted;
  std::thread external([&]
  {
    g_application.LockFrameMoveGuard();
    admitted.Set();
    g_application.UnlockFrameMoveGuard();
  });

  const bool completed = g_application.RunWithExternalCalls(
      [&] { return admitted.Wait(std::chrono::seconds(2)); });
  external.join();
  EXPECT_TRUE(completed);
  g_application.UnlockFrameMoveGuard();
  g_application.UnlockFrameMoveGuard();
  // A fresh external acquisition after the operation proves both recursive
  // ownership levels were restored to the original caller.
  g_application.LockFrameMoveGuard();
  g_application.UnlockFrameMoveGuard();
}

TEST(TestGUIWindowDispatch, ModalActionTransitionDoesNotRetargetUnderlyingAction)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();
  constexpr int oldWindowId = 5155;
  constexpr int newWindowId = 5156;
  auto* oldWindow = new CTestActionWindow(oldWindowId);
  auto* newWindow = new CTestActionWindow(newWindowId);
  auto* dialog = new CActionTransitionDialog(manager, newWindowId);
  ASSERT_TRUE(manager.Add(oldWindow));
  ASSERT_TRUE(manager.Add(newWindow));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(oldWindowId);
  manager.RegisterDialog(dialog);
  ASSERT_EQ(manager.GetTopmostModalDialog(), WINDOW_DIALOG_FULLSCREEN_INFO);

  EXPECT_FALSE(manager.OnAction(CAction(ACTION_MOVE_LEFT)));
  EXPECT_EQ(dialog->actions, 1);
  EXPECT_EQ(manager.GetActiveWindow(), newWindowId);
  EXPECT_EQ(oldWindow->actions, 0);
  EXPECT_EQ(newWindow->actions, 0);
  manager.RemoveDialog(dialog->GetID());
  manager.Remove(oldWindowId);
  manager.Remove(newWindowId);
  manager.Remove(dialog->GetID());
}

TEST(TestGUIWindowDispatch, MessageTargetCanUnregisterItselfDuringBroadcast)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  CTestMessageTarget self;
  CTestMessageTarget later;
  self.SetOnMessage([&] { manager.RemoveMsgTarget(&self); });
  manager.AddMsgTarget(&self);
  manager.AddMsgTarget(&later);

  CGUIMessage first(GUI_MSG_NOTIFY_ALL, 0, 0);
  manager.SendMessage(first);
  CGUIMessage second(GUI_MSG_NOTIFY_ALL, 0, 0);
  manager.SendMessage(second);

  EXPECT_EQ(self.calls, 1);
  EXPECT_EQ(later.calls, 2);
  manager.RemoveMsgTarget(&later);
}

TEST(TestGUIWindowDispatch, MessageTargetRemovalReplacementAndNestedBroadcastUseExactRegistration)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  std::vector<std::string> order;
  CTestMessageTarget replacement([&] { order.emplace_back("B"); });
  bool changed = false;
  CTestMessageTarget first([&]
  {
    order.emplace_back("A");
    if (changed)
      return;
    changed = true;
    manager.RemoveMsgTarget(&replacement);
    manager.AddMsgTarget(&replacement);
    CGUIMessage nested(GUI_MSG_NOTIFY_ALL, 0, 0);
    manager.SendMessage(nested);
  });
  manager.AddMsgTarget(&first);
  manager.AddMsgTarget(&replacement);

  CGUIMessage outer(GUI_MSG_NOTIFY_ALL, 0, 0);
  manager.SendMessage(outer);
  EXPECT_EQ(order, (std::vector<std::string>{"A", "A", "B"}));

  order.clear();
  CGUIMessage next(GUI_MSG_NOTIFY_ALL, 0, 0);
  manager.SendMessage(next);
  EXPECT_EQ(order, (std::vector<std::string>{"A", "B"}));
  manager.RemoveMsgTarget(&first);
  manager.RemoveMsgTarget(&replacement);
}

TEST(TestGUIWindowDispatch, DuplicateMessageTargetRegistrationsPreserveRecipientMultiplicity)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  CTestMessageTarget target;
  manager.AddMsgTarget(&target);
  manager.AddMsgTarget(&target);

  CGUIMessage broadcast(GUI_MSG_NOTIFY_ALL, 0, 0);
  manager.SendMessage(broadcast);
  EXPECT_EQ(2, target.calls);
  manager.RemoveMsgTarget(&target);

  CGUIMessage afterRemoval(GUI_MSG_NOTIFY_ALL, 0, 0);
  manager.SendMessage(afterRemoval);
  EXPECT_EQ(2, target.calls);
}

TEST(TestGUIWindowDispatch, RemovingMessageTargetWaitsForConcurrentCallbackRetirement)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  std::promise<void> entered;
  std::promise<void> resume;
  auto resumeFuture = resume.get_future().share();
  std::atomic<int> calls{0};
  auto target = std::make_unique<CTestMessageTarget>([&]
  {
    entered.set_value();
    ++calls;
    resumeFuture.wait();
  });
  manager.AddMsgTarget(target.get());

  std::thread dispatch([&]
  {
    CGUIMessage message(GUI_MSG_NOTIFY_ALL, 0, 0);
    manager.SendMessage(message);
  });
  auto enteredFuture = entered.get_future();
  const bool callbackEntered =
      enteredFuture.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  if (!callbackEntered)
  {
    resume.set_value();
    dispatch.join();
    FAIL() << "message target callback did not begin";
  }

  std::promise<void> removed;
  auto removedFuture = removed.get_future();
  std::thread retirement([&]
  {
    manager.RemoveMsgTarget(target.get());
    target.reset();
    removed.set_value();
  });
  EXPECT_EQ(removedFuture.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
  resume.set_value();
  dispatch.join();
  retirement.join();
  EXPECT_EQ(removedFuture.wait_for(std::chrono::milliseconds(0)), std::future_status::ready);
  EXPECT_EQ(calls.load(), 1);
  EXPECT_FALSE(target);
}

TEST(TestGUIWindowTransition, PreviousWindowDefersHistoryMutationUntilCloseCompletes)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();

  auto* home = new CTestAnimatedWindow(5200);
  auto* child = new CTestAnimatedWindow(5201);
  ASSERT_TRUE(manager.Add(home));
  ASSERT_TRUE(manager.Add(child));
  manager.ActivateWindow(5200);
  manager.ActivateWindow(5201);
  ASSERT_EQ(manager.GetActiveWindow(), 5200); // home close is pending
  manager.AfterRender();
  manager.FrameMove();
  ASSERT_EQ(manager.GetActiveWindow(), 5201);

  manager.PreviousWindow();
  EXPECT_EQ(manager.GetActiveWindow(), 5201);
  EXPECT_EQ(child->CloseAnimationStarts(), 1);
  manager.FrameMove();
  EXPECT_EQ(manager.GetActiveWindow(), 5201); // no premature history mutation
  manager.AfterRender();
  manager.FrameMove();
  EXPECT_EQ(manager.GetActiveWindow(), 5200);
  EXPECT_EQ(child->CloseAnimationStarts(), 1);
  manager.Remove(5200);
  manager.Remove(5201);
}

TEST(TestGUIWindowTransition, ShutdownCancelsDeferredActivationWithoutStaleReplay)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();

  auto* source = new CTestAnimatedWindow(5300);
  auto* target = new CTestAnimatedWindow(5301);
  const int targetId = target->GetID();
  ASSERT_TRUE(manager.Add(source));
  ASSERT_TRUE(manager.Add(target));
  manager.ActivateWindow(5300);
  manager.ActivateWindow(5301);
  ASSERT_FALSE(target->Activated());

  manager.Remove(5300);
  manager.Remove(5301);
  manager.DeInitialize();
  manager.FrameMove();
  EXPECT_NE(manager.GetActiveWindow(), targetId);
  EXPECT_EQ(manager.GetWindow(targetId), nullptr);
}

TEST(TestGUIWindowTransition, AfterRenderPropagatesDirtyDialogToTheActiveWindow)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();

  auto* activeWindow = new CTestAnimatedWindow(5400);
  auto* dialog = new CTestRunningDialog(5401);
  ASSERT_TRUE(manager.Add(activeWindow));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(5400);
  manager.RegisterDialog(dialog);
  dialog->SetRunning(true);

  CDirtyRegionList dirtyRegions;
  for (unsigned int currentTime = 1; currentTime <= 4 && activeWindow->IsControlDirty();
       ++currentTime)
    activeWindow->DoProcess(currentTime, dirtyRegions);
  ASSERT_FALSE(activeWindow->IsControlDirty());
  dialog->MarkDirtyRegion();
  ASSERT_TRUE(dialog->IsControlDirty());

  CServiceBroker::GetSettingsComponent()
      ->GetAdvancedSettings()->m_guiSmartRedraw = true;

  manager.AfterRender();

  EXPECT_TRUE(activeWindow->IsControlDirty());
  dialog->SetRunning(false);
  manager.Remove(5400);
  manager.Remove(5401);
}

TEST(TestGUIWindowTransition, AfterRenderDoesNotInvalidateCleanWindowWithoutSmartRedraw)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();

  auto* activeWindow = new CTestAnimatedWindow(5400);
  auto* dialog = new CTestRunningDialog(5401);
  ASSERT_TRUE(manager.Add(activeWindow));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(5400);
  manager.RegisterDialog(dialog);
  dialog->SetRunning(true);

  CDirtyRegionList dirtyRegions;
  for (unsigned int currentTime = 1; currentTime <= 4 && activeWindow->IsControlDirty();
       ++currentTime)
    activeWindow->DoProcess(currentTime, dirtyRegions);
  ASSERT_FALSE(activeWindow->IsControlDirty());
  dialog->MarkDirtyRegion();
  ASSERT_TRUE(dialog->IsControlDirty());

  CServiceBroker::GetSettingsComponent()
      ->GetAdvancedSettings()->m_guiSmartRedraw = false;

  manager.AfterRender();

  EXPECT_FALSE(activeWindow->IsControlDirty());
  EXPECT_TRUE(dialog->IsControlDirty());
  dialog->SetRunning(false);
  manager.Remove(5400);
  manager.Remove(5401);
}


TEST(TestGUIWindowTransition, NestedAfterRenderNormalWithoutSmartRedraw)
{
  CTestNestedRenderCallback callback;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();
  callback.manager = &manager;
  manager.SetCallback(callback);

  auto* activeWindow = new CTestAnimatedWindow(5400);
  auto* dialog = new CTestRunningDialog(5401);
  ASSERT_TRUE(manager.Add(activeWindow));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(5400);
  manager.RegisterDialog(dialog);
  dialog->SetRunning(true);

  CDirtyRegionList dirtyRegions;
  for (unsigned int currentTime = 1; currentTime <= 4 && activeWindow->IsControlDirty();
       ++currentTime)
    activeWindow->DoProcess(currentTime, dirtyRegions);
  ASSERT_FALSE(activeWindow->IsControlDirty());
  dialog->MarkDirtyRegion();
  ASSERT_TRUE(dialog->IsControlDirty());

  CServiceBroker::GetSettingsComponent()
      ->GetAdvancedSettings()->m_guiSmartRedraw = false;

  {
    std::unique_lock lock(winSystem.GetGfxContext());
    dialog->RunNestedRenderPass(false);
  }

  EXPECT_EQ(callback.processCalls, 1);
  EXPECT_EQ(callback.frameMoveCalls, 1);
  EXPECT_EQ(callback.renderCalls, 1);
  EXPECT_EQ(callback.eventsRequested, true);
  EXPECT_TRUE(callback.guiProcessingRequested);

  EXPECT_EQ(activeWindow->IsControlDirty(), false)
      << "Unexpected nested propagation";
  EXPECT_TRUE(dialog->IsControlDirty());
  dialog->SetRunning(false);
  manager.Remove(5400);
  manager.Remove(5401);
}

TEST(TestGUIWindowTransition, NestedAfterRenderOnlyWithoutSmartRedraw)
{
  CTestNestedRenderCallback callback;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();
  callback.manager = &manager;
  manager.SetCallback(callback);

  auto* activeWindow = new CTestAnimatedWindow(5400);
  auto* dialog = new CTestRunningDialog(5401);
  ASSERT_TRUE(manager.Add(activeWindow));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(5400);
  manager.RegisterDialog(dialog);
  dialog->SetRunning(true);

  CDirtyRegionList dirtyRegions;
  for (unsigned int currentTime = 1; currentTime <= 4 && activeWindow->IsControlDirty();
       ++currentTime)
    activeWindow->DoProcess(currentTime, dirtyRegions);
  ASSERT_FALSE(activeWindow->IsControlDirty());
  dialog->MarkDirtyRegion();
  ASSERT_TRUE(dialog->IsControlDirty());

  CServiceBroker::GetSettingsComponent()
      ->GetAdvancedSettings()->m_guiSmartRedraw = false;

  {
    std::unique_lock lock(winSystem.GetGfxContext());
    dialog->RunNestedRenderPass(true);
  }

  EXPECT_EQ(callback.processCalls, 0);
  EXPECT_EQ(callback.frameMoveCalls, 1);
  EXPECT_EQ(callback.renderCalls, 1);
  EXPECT_EQ(callback.eventsRequested, false);
  EXPECT_TRUE(callback.guiProcessingRequested);

  EXPECT_EQ(activeWindow->IsControlDirty(), false)
      << "Unexpected nested propagation";
  EXPECT_TRUE(dialog->IsControlDirty());
  dialog->SetRunning(false);
  manager.Remove(5400);
  manager.Remove(5401);
}

TEST(TestGUIWindowTransition, NestedAfterRenderNormalWithSmartRedraw)
{
  CTestNestedRenderCallback callback;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();
  callback.manager = &manager;
  manager.SetCallback(callback);

  auto* activeWindow = new CTestAnimatedWindow(5400);
  auto* dialog = new CTestRunningDialog(5401);
  ASSERT_TRUE(manager.Add(activeWindow));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(5400);
  manager.RegisterDialog(dialog);
  dialog->SetRunning(true);

  CDirtyRegionList dirtyRegions;
  for (unsigned int currentTime = 1; currentTime <= 4 && activeWindow->IsControlDirty();
       ++currentTime)
    activeWindow->DoProcess(currentTime, dirtyRegions);
  ASSERT_FALSE(activeWindow->IsControlDirty());
  dialog->MarkDirtyRegion();
  ASSERT_TRUE(dialog->IsControlDirty());

  CServiceBroker::GetSettingsComponent()
      ->GetAdvancedSettings()->m_guiSmartRedraw = true;

  {
    std::unique_lock lock(winSystem.GetGfxContext());
    dialog->RunNestedRenderPass(false);
  }

  EXPECT_EQ(callback.processCalls, 1);
  EXPECT_EQ(callback.frameMoveCalls, 1);
  EXPECT_EQ(callback.renderCalls, 1);
  EXPECT_EQ(callback.eventsRequested, true);
  EXPECT_TRUE(callback.guiProcessingRequested);

  EXPECT_EQ(activeWindow->IsControlDirty(), true)
      << "Unexpected nested propagation";
  EXPECT_TRUE(dialog->IsControlDirty());
  dialog->SetRunning(false);
  manager.Remove(5400);
  manager.Remove(5401);
}

TEST(TestGUIWindowTransition, NestedAfterRenderOnlyWithSmartRedraw)
{
  CTestNestedRenderCallback callback;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();
  callback.manager = &manager;
  manager.SetCallback(callback);

  auto* activeWindow = new CTestAnimatedWindow(5400);
  auto* dialog = new CTestRunningDialog(5401);
  ASSERT_TRUE(manager.Add(activeWindow));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(5400);
  manager.RegisterDialog(dialog);
  dialog->SetRunning(true);

  CDirtyRegionList dirtyRegions;
  for (unsigned int currentTime = 1; currentTime <= 4 && activeWindow->IsControlDirty();
       ++currentTime)
    activeWindow->DoProcess(currentTime, dirtyRegions);
  ASSERT_FALSE(activeWindow->IsControlDirty());
  dialog->MarkDirtyRegion();
  ASSERT_TRUE(dialog->IsControlDirty());

  CServiceBroker::GetSettingsComponent()
      ->GetAdvancedSettings()->m_guiSmartRedraw = true;

  {
    std::unique_lock lock(winSystem.GetGfxContext());
    dialog->RunNestedRenderPass(true);
  }

  EXPECT_EQ(callback.processCalls, 0);
  EXPECT_EQ(callback.frameMoveCalls, 1);
  EXPECT_EQ(callback.renderCalls, 1);
  EXPECT_EQ(callback.eventsRequested, false);
  EXPECT_TRUE(callback.guiProcessingRequested);

  EXPECT_EQ(activeWindow->IsControlDirty(), true)
      << "Unexpected nested propagation";
  EXPECT_TRUE(dialog->IsControlDirty());
  dialog->SetRunning(false);
  manager.Remove(5400);
  manager.Remove(5401);
}

TEST(TestGUIWindowTransition, UnrenderedGuiWithoutFullscreenWindowRemainsRejected)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();

  EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
}


TEST(TestGUIWindowTransition, InactiveStandardOsdDoesNotBlockCleanGui)
{
  // Exercise the actual window-manager predicate. Force a full render
  // so the initial unrendered latch can be consumed without relying
  // on dirty-region solver configuration.
  class CZeroAgeWinSystem : public CTestWinSystem
  {
  public:
    int GetBufferAge() override { return 0; }
  };

  CZeroAgeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();

  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  auto* osd = new CTestRunningDialog(WINDOW_DIALOG_VIDEO_OSD);

  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(osd));

  // Consume the initial global invalidation without activating an
  // unrelated window or constructing a live skin.
  ASSERT_TRUE(manager.Render());

  CDirtyRegionList dirtyRegions;
  for (unsigned int currentTime = 1;
       currentTime <= 4 && fullscreen->IsControlDirty();
       ++currentTime)
  {
    fullscreen->DoProcess(currentTime, dirtyRegions);
  }

  ASSERT_FALSE(fullscreen->IsControlDirty());
  ASSERT_FALSE(osd->IsDialogRunning());
  ASSERT_FALSE(manager.HasDirtyRegions());

  osd->MarkDirtyRegion();
  ASSERT_TRUE(osd->IsControlDirty());

  EXPECT_FALSE(manager.HasUnrenderedGuiChanges())
      << "Inactive standard OSD must not reject clean GUI";

  // The optimisation must not consume the dormant dialog's state.
  EXPECT_TRUE(osd->IsControlDirty());

  // Once running, the same dirty state must block retention.
  osd->SetRunning(true);
  EXPECT_TRUE(manager.HasUnrenderedGuiChanges());

  osd->SetRunning(false);

  // Opening/registration must still create a global obligation,
  // independent of the inactive dialog's local dirty state.
  manager.RegisterDialog(osd);
  EXPECT_TRUE(manager.HasUnrenderedGuiChanges());

  ASSERT_TRUE(manager.Render());

  // Removal must invalidate the area previously occupied by the dialog.
  manager.RemoveDialog(WINDOW_DIALOG_VIDEO_OSD);
  EXPECT_TRUE(manager.HasPendingInvalidation());
  EXPECT_TRUE(manager.HasUnrenderedGuiChanges());

  manager.Remove(WINDOW_DIALOG_VIDEO_OSD);
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
}

TEST(TestGUIWindowTransition, QualifiedWaylandCompositeEnablesRetainedVideoOsd)
{
  class CCompositedWinSystem : public CTestWinSystem
  {
  public:
    const std::string GetName() override { return name; }
    bool CanRetainGuiForVideo() const override { return qualified; }
    std::string name{"wayland"};
    bool qualified{false};
  } winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  EXPECT_FALSE(CGUIWindowManager::IsRetainedVideoOsdEnabled());
  winSystem.qualified = true;
  EXPECT_TRUE(CGUIWindowManager::IsRetainedVideoOsdEnabled())
      << "Qualified Wayland composite must enable retention by default";
  winSystem.name = "unqualified";
  EXPECT_FALSE(CGUIWindowManager::IsRetainedVideoOsdEnabled());
  winSystem.name = "wayland-vulkan";
  winSystem.qualified = false;
  EXPECT_TRUE(CGUIWindowManager::IsRetainedVideoOsdEnabled());
}

TEST(TestGUIWindowTransition, StableMediaInformationQualifiesForRetention)
{
  class CProcessedDialog : public CTestRunningDialog
  {
  public:
    explicit CProcessedDialog(int id) : CTestRunningDialog(id) {}

    void SetProcessed(bool processed)
    {
      m_hasProcessed = processed;
    }
  };

  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();

  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  auto* osd = new CProcessedDialog(WINDOW_DIALOG_VIDEO_OSD);
  auto* mediaInfo = new CProcessedDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  auto* unrelated = new CProcessedDialog(5490);

  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(osd));
  ASSERT_TRUE(manager.Add(mediaInfo));
  ASSERT_TRUE(manager.Add(unrelated));

  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_FULLSCREEN_VIDEO);

  CDirtyRegionList dirtyRegions;
  fullscreen->DoProcess(1, dirtyRegions);
  ASSERT_TRUE(fullscreen->HasProcessed());

  // Legacy OSD qualification still requires a dialog. Native publication can
  // use the processed fullscreen window with no active dialogs.
  EXPECT_FALSE(manager.HasStableVideoOsd());
  EXPECT_TRUE(manager.HasStableVideoOsd(true));

  // Existing ordinary OSD admission must remain unchanged.
  manager.RegisterDialog(osd);
  osd->SetRunning(true);
  osd->SetProcessed(true);
  ASSERT_TRUE(osd->HasProcessed());

  EXPECT_TRUE(manager.HasStableVideoOsd());

  // Media Information may coexist with the standard OSD.
  manager.RegisterDialog(mediaInfo);
  mediaInfo->SetRunning(true);
  mediaInfo->SetProcessed(false);

  EXPECT_FALSE(manager.HasStableVideoOsd());

  mediaInfo->SetProcessed(true);
  ASSERT_TRUE(mediaInfo->HasProcessed());

  EXPECT_TRUE(manager.HasStableVideoOsd())
      << "Processed Media Information with ordinary OSD must qualify";

  // Media Information does not depend on the standard OSD being open.
  osd->SetRunning(false);
  manager.RemoveDialog(WINDOW_DIALOG_VIDEO_OSD);

  EXPECT_TRUE(manager.HasStableVideoOsd())
      << "Processed Media Information alone must qualify";
  EXPECT_EQ(manager.GetTopmostDialog(), WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  EXPECT_TRUE(manager.CanObserveRetainedVideoComposition(false))
      << "A processed dialog is not itself a composition obligation";

  // Loss of processed state must fail closed.
  mediaInfo->SetProcessed(false);
  EXPECT_FALSE(manager.HasStableVideoOsd());
  EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(false));
  EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(true));

  mediaInfo->SetProcessed(true);

  // Other dialogs remain outside the qualified set.
  manager.RegisterDialog(unrelated);
  unrelated->SetRunning(true);
  unrelated->SetProcessed(true);

  EXPECT_FALSE(manager.HasStableVideoOsd());
  EXPECT_FALSE(manager.HasStableVideoOsd(true));
  EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(false));
  EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(true));

  unrelated->SetRunning(false);
  manager.RemoveDialog(5490);

  mediaInfo->SetRunning(false);
  manager.RemoveDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO);

  EXPECT_FALSE(manager.HasStableVideoOsd());

  manager.Remove(5490);
  manager.Remove(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  manager.Remove(WINDOW_DIALOG_VIDEO_OSD);
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
}

TEST(TestGUIWindowTransition, DormantDialogsDoNotProcessButCloseAndPollingObligationsDo)
{
  class CProcessingDialog : public CGUIDialog
  {
  public:
    explicit CProcessingDialog(int id) : CGUIDialog(id, "") {}

    void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override
    {
      ++calls;
      CGUIDialog::DoProcess(currentTime, dirtyregions);
    }

    void SetPreviouslyRunning() { m_wasRunning = true; }
    void SetActiveForTest(bool active) { m_active = active; }
    void SetClosingForTest(bool closing) { SetWindowClosing(closing); }
    void InstallVisibilityCondition(const std::string& expression = "true")
    {
      m_visibleCondition = CServiceBroker::GetGUI()->GetInfoManager().Register(expression, GetID());
      ASSERT_TRUE(m_visibleCondition);
    }
    bool OnMessage(CGUIMessage& message) override
    {
      if (message.GetMessage() == GUI_MSG_WINDOW_DEINIT)
      {
        ++deinitCalls;
        m_active = false;
        return true;
      }
      return CGUIDialog::OnMessage(message);
    }
    unsigned int deinitCalls{0};
    void ClearVisibilityCondition() { m_visibleCondition.reset(); }

    unsigned int calls{0};
  };

  class CPollingDialog : public CProcessingDialog
  {
  public:
    using CProcessingDialog::CProcessingDialog;
    bool NeedsDialogProcessing() const override { return true; }
  };

  // Add-on or other non-CGUIDialog implementations retain the default contract.
  class CExternalDialog : public CGUIWindow
  {
  public:
    explicit CExternalDialog(int id) : CGUIWindow(id, "") {}
    bool IsDialog() const override { return true; }
    void DoProcess(unsigned int, CDirtyRegionList&) override { ++calls; }

    unsigned int calls{0};
  };

  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();

  // Remove registered windows before GUI component teardown,
  // including when a fatal assertion exits the test early.
  struct CRegisteredWindowCleanup
  {
    CGUIWindowManager& manager;

    ~CRegisteredWindowCleanup()
    {
      for (const int id : {5492, 5491, 5490, WINDOW_HOME})
      {
        if (manager.GetWindow(id))
          manager.Remove(id);
      }
    }
  } cleanup{manager};

  auto* home = new CTestAnimatedWindow(WINDOW_HOME);
  auto* dormant = new CProcessingDialog(5490);
  auto* polling = new CPollingDialog(5491);
  auto* external = new CExternalDialog(5492);
  ASSERT_TRUE(manager.Add(home));
  ASSERT_TRUE(manager.Add(dormant));
  ASSERT_TRUE(manager.Add(polling));
  ASSERT_TRUE(manager.Add(external));
  manager.ActivateWindow(WINDOW_HOME);

  EXPECT_FALSE(dormant->NeedsDialogProcessing());
  dormant->SetActiveForTest(true);
  EXPECT_TRUE(dormant->NeedsDialogProcessing());
  dormant->SetActiveForTest(false);
  dormant->SetClosingForTest(true);
  EXPECT_TRUE(dormant->NeedsDialogProcessing());
  dormant->SetClosingForTest(false);
  dormant->SetAutoClose(100);
  EXPECT_TRUE(dormant->NeedsDialogProcessing());
  dormant->CancelAutoClose();
  dormant->InstallVisibilityCondition();
  EXPECT_TRUE(dormant->NeedsDialogProcessing());
  EXPECT_TRUE(dormant->HasDormantVisibilityOnlyState());
  dormant->SetActiveForTest(true);
  EXPECT_FALSE(dormant->HasDormantVisibilityOnlyState());
  dormant->SetActiveForTest(false);
  dormant->SetClosingForTest(true);
  EXPECT_FALSE(dormant->HasDormantVisibilityOnlyState());
  dormant->SetClosingForTest(false);
  dormant->SetAutoClose(100);
  EXPECT_FALSE(dormant->HasDormantVisibilityOnlyState());
  dormant->CancelAutoClose();
  EXPECT_TRUE(dormant->HasDormantVisibilityOnlyState());
  dormant->ClearVisibilityCondition();
  EXPECT_FALSE(dormant->HasDormantVisibilityOnlyState());

  manager.Process(1);
  EXPECT_EQ(dormant->calls, 0u);
  EXPECT_EQ(polling->calls, 1u);
  EXPECT_EQ(external->calls, 1u);

  dormant->SetPreviouslyRunning();
  ASSERT_TRUE(dormant->NeedsDialogProcessing());
  manager.Process(2);
  EXPECT_EQ(dormant->calls, 1u);
  EXPECT_FALSE(dormant->NeedsDialogProcessing());

  manager.Process(3);
  EXPECT_EQ(dormant->calls, 1u);
  EXPECT_EQ(polling->calls, 3u);
  EXPECT_EQ(external->calls, 3u);

  // The final inactive pass actually contributes the previous dirty region.
  dormant->SetPreviouslyRunning();
  CDirtyRegionList regions;
  dormant->DoProcess(4, regions);
  EXPECT_EQ(regions.size(), 1u);
  EXPECT_FALSE(dormant->NeedsDialogProcessing());

  // A false visibility condition must still close an active dialog and
  // contribute its old render region exactly once. Inactive dialogs keep
  // evaluating their condition but have no further close obligation.
  dormant->InstallVisibilityCondition("false");
  dormant->SetActiveForTest(true);
  dormant->SetPreviouslyRunning();
  CDirtyRegionList closingRegions;
  {
    std::unique_lock lock(winSystem.GetGfxContext());
    dormant->DoProcess(5, closingRegions);
    EXPECT_FALSE(dormant->IsDialogRunning());
    EXPECT_EQ(dormant->deinitCalls, 1u);
    ASSERT_EQ(closingRegions.size(), 1u);
    EXPECT_TRUE(dormant->NeedsDialogProcessing());
    closingRegions.clear();
    dormant->DoProcess(6, closingRegions);
    EXPECT_EQ(dormant->deinitCalls, 1u);
    EXPECT_TRUE(closingRegions.empty());
  }
  dormant->ClearVisibilityCondition();
}

TEST(TestGUIWindowTransition, EmptyProcessedRegionsDoNotPublishGuiWork)
{
  class CZeroAgeWinSystem : public CTestWinSystem
  {
  public:
    CZeroAgeWinSystem()
    {
      static_cast<CTestRenderSystem*>(GetRenderSystem())->backend = RenderBackend::VULKAN;
    }
    const std::string GetName() override { return "wayland-vulkan"; }
    int GetBufferAge() override { return 0; }
  };

  // Model an external dialog whose processing continues while it is inactive.
  // Processing must still run, even when none of its regions cover pixels.
  class CExternalDialog : public CGUIWindow
  {
  public:
    CExternalDialog() : CGUIWindow(5494, "") {}
    bool IsDialog() const override { return true; }
    void DoProcess(unsigned int, CDirtyRegionList& regions) override
    {
      ++calls;
      if (!emit)
        return;
      regions.emplace_back();
      regions.emplace_back(4.0f, 8.0f, 4.0f, 20.0f);
      regions.emplace_back(4.0f, 8.0f, 20.0f, 8.0f);
      if (realRegion)
        regions.emplace_back(4.25f, 8.25f, 4.75f, 8.75f);
    }
    bool emit{false};
    bool realRegion{false};
    unsigned int calls{0};
  };

  CZeroAgeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  struct CRegisteredWindowCleanup
  {
    CGUIWindowManager& manager;
    ~CRegisteredWindowCleanup()
    {
      for (const int id : {5494, WINDOW_DIALOG_VIDEO_OSD, WINDOW_FULLSCREEN_VIDEO})
      {
        if (manager.GetWindow(id))
          manager.Remove(id);
      }
    }
  } cleanup{manager};

  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  auto* osd = new CTestRunningDialog(WINDOW_DIALOG_VIDEO_OSD);
  auto* external = new CExternalDialog();
  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(osd));
  ASSERT_TRUE(manager.Add(external));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  unsigned int time = 1;
  for (unsigned int i = 0; i < 4; ++i)
  {
    manager.Process(time++);
    ASSERT_TRUE(manager.Render());
    manager.AfterRender();
  }
  ASSERT_FALSE(manager.HasDirtyRegions());
  ASSERT_FALSE(manager.HasUnrenderedGuiChanges());
  ASSERT_FALSE(external->IsDialogRunning());

  external->emit = true;
  const auto before = external->calls;
  for (unsigned int i = 0; i < 3; ++i)
  {
    manager.Process(time++);
    EXPECT_FALSE(manager.HasDirtyRegions()) << "Empty processed regions";
    EXPECT_FALSE(manager.HasUnrenderedGuiChanges()) << "Empty processed regions";
  }
  EXPECT_EQ(external->calls, before + 3);

  // Preserve real geometry, even subpixel geometry, in a mixed contribution.
  external->realRegion = true;
  manager.Process(time++);
  EXPECT_TRUE(manager.HasDirtyRegions());
  EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  external->realRegion = false;
  manager.Process(time++);
  EXPECT_FALSE(manager.HasDirtyRegions()) << "Empty processed regions";
  // A subsequent empty traversal cannot retire the prior real obligation.
  EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  EXPECT_FALSE(manager.HasUnrenderedGuiChanges());

  // Explicit publication and invalidation are separate authorities.
  manager.RequestGuiPublication();
  manager.Process(time++);
  EXPECT_TRUE(manager.HasPendingGuiPublication());
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  EXPECT_FALSE(manager.HasPendingGuiPublication());
  manager.MarkDirty();
  manager.Process(time++);
  EXPECT_TRUE(manager.HasPendingInvalidation());
  EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  EXPECT_FALSE(manager.HasPendingInvalidation());
  EXPECT_FALSE(manager.HasUnrenderedGuiChanges());
}

TEST(TestGUIWindowTransition, DetachedPythonDialogDoesNotPublishPrivateAnimationDamage)
{
  // Model a Python-owned dialog which remains in the window registry and
  // processes an animated image even though it cannot be rendered.
  class CExternalDialog : public CGUIWindow
  {
  public:
    CExternalDialog() : CGUIWindow(WINDOW_PYTHON_START, "") {}
    bool IsDialog() const override { return true; }
    bool IsDialogRunning() const override { return running; }
    void DoProcess(unsigned int, CDirtyRegionList& dirtyregions) override
    {
      ++calls;
      if (onProcess)
        onProcess();
      if (emit)
        dirtyregions.emplace_back(CRect(1420, 1094, 1499, 1173));
    }
    bool running{false};
    bool emit{false};
    unsigned int calls{0};
    std::function<void()> onProcess;
  };
  class CZeroAgeWinSystem : public CTestWinSystem
  {
  public:
    CZeroAgeWinSystem()
    {
      static_cast<CTestRenderSystem*>(GetRenderSystem())->backend = RenderBackend::VULKAN;
    }
    const std::string GetName() override { return "wayland-vulkan"; }
    int GetBufferAge() override { return 0; }
  };

  CZeroAgeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup()
    {
      manager.RemoveDialog(WINDOW_PYTHON_START);
      for (const int id : {WINDOW_PYTHON_START, WINDOW_DIALOG_VIDEO_OSD, WINDOW_FULLSCREEN_VIDEO})
      {
        if (manager.GetWindow(id))
          manager.Remove(id);
      }
    }
  } cleanup{manager};
  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  auto* osd = new CTestRunningDialog(WINDOW_DIALOG_VIDEO_OSD);
  auto* dialog = new CExternalDialog;
  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(osd));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  unsigned int time = 1;
  for (unsigned int i = 0; i < 4; ++i)
  {
    manager.Process(time++);
    ASSERT_TRUE(manager.Render());
    manager.AfterRender();
  }
  ASSERT_FALSE(manager.HasDirtyRegions());
  ASSERT_FALSE(manager.HasUnrenderedGuiChanges());
  const auto before = dialog->calls;
  dialog->emit = true;

  manager.Process(time++);
  EXPECT_EQ(dialog->calls, before + 1u);
  EXPECT_FALSE(manager.HasDirtyRegions()) << "Detached animation is not screen damage";
  EXPECT_FALSE(manager.HasUnrenderedGuiChanges()) << "Detached animation is not screen damage";
  manager.Process(time++);
  EXPECT_EQ(dialog->calls, before + 2u);
  EXPECT_FALSE(manager.HasDirtyRegions()) << "Detached animation is not screen damage";
  EXPECT_FALSE(manager.HasUnrenderedGuiChanges()) << "Detached animation is not screen damage";

  // A dialog becoming registered during the same traversal must publish its
  // region. The conservative path also retains registered inactive damage.
  dialog->onProcess = [&]() { manager.RegisterDialog(dialog); };
  manager.Process(time++);
  EXPECT_TRUE(manager.HasDirtyRegions());
  dialog->onProcess = {};
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  manager.Process(time++);
  EXPECT_TRUE(manager.HasDirtyRegions());

  dialog->running = true;
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  manager.Process(time++);
  EXPECT_TRUE(manager.HasDirtyRegions());

  // Explicit removal invalidates the previous composition independently of
  // the dialog's local dirty list; subsequent dormant passes are quiet.
  dialog->running = false;
  manager.RemoveDialog(WINDOW_PYTHON_START);
  manager.Process(time++);
  EXPECT_TRUE(manager.HasPendingInvalidation());
  EXPECT_TRUE(manager.HasDirtyRegions());
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  manager.Process(time++);
  EXPECT_EQ(dialog->calls, before + 7u);
  EXPECT_FALSE(manager.HasDirtyRegions()) << "Detached animation is not screen damage";
  EXPECT_FALSE(manager.HasUnrenderedGuiChanges()) << "Detached animation is not screen damage";
}

TEST(TestGUIWindowTransition, ProcessingSnapshotSurvivesDialogReplacement)
{
  class CTrackedDialog : public CGUIWindow
  {
  public:
    CTrackedDialog(int id, unsigned int& calls, unsigned int& destroyed)
      : CGUIWindow(id, ""), m_calls(calls), m_destroyed(destroyed)
    {
    }

    ~CTrackedDialog() override { ++m_destroyed; }

    bool IsDialog() const override { return true; }

    void DoProcess(unsigned int, CDirtyRegionList&) override
    {
      ++m_calls;
      if (onProcess)
        onProcess();
    }

    std::function<void()> onProcess;

  private:
    unsigned int& m_calls;
    unsigned int& m_destroyed;
  };

  unsigned int originalCalls = 0;
  unsigned int originalDestroyed = 0;
  unsigned int replacementCalls = 0;
  unsigned int replacementDestroyed = 0;

  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();

  constexpr int dialogId = 5493;

  struct CRegisteredWindowCleanup
  {
    CGUIWindowManager& manager;
    int id;

    ~CRegisteredWindowCleanup()
    {
      if (manager.GetWindow(id))
        manager.Remove(id);
    }
  } cleanup{manager, dialogId};

  auto* original =
      new CTrackedDialog(dialogId, originalCalls, originalDestroyed);
  ASSERT_TRUE(manager.Add(original));

  manager.Process(1);
  manager.Process(2);

  EXPECT_EQ(originalCalls, 2u);
  EXPECT_EQ(originalDestroyed, 0u);

  original->onProcess = [&]()
  {
    manager.Remove(dialogId);

    // The current immutable snapshot must retain this object.
    EXPECT_EQ(originalDestroyed, 0u);

    ASSERT_TRUE(manager.Add(
        new CTrackedDialog(dialogId, replacementCalls, replacementDestroyed)));

    // The replacement belongs to the next processing snapshot.
    EXPECT_EQ(replacementCalls, 0u);
  };

  manager.Process(3);

  EXPECT_EQ(originalCalls, 3u);
  EXPECT_EQ(originalDestroyed, 1u);
  EXPECT_EQ(replacementCalls, 0u);

  manager.Process(4);
  manager.Process(5);

  EXPECT_EQ(originalCalls, 3u);
  EXPECT_EQ(replacementCalls, 2u);
  EXPECT_EQ(replacementDestroyed, 0u);

  // Outside an active processing pass, the cache must not extend
  // the lifetime of a removed window.
  manager.Remove(dialogId);
  EXPECT_EQ(replacementDestroyed, 1u);

  manager.Process(6);
  EXPECT_EQ(replacementCalls, 2u);
}

TEST(TestGUIWindowTransition, QualifiedGuiDepthIsPreparedOnlyForActualRendering)
{
  class CDepthWinSystem : public CTestWinSystem
  {
  public:
    CDepthWinSystem()
    {
      static_cast<CTestRenderSystem*>(GetRenderSystem())->backend = RenderBackend::VULKAN;
    }
    const std::string GetName() override { return "wayland-vulkan"; }
    int GetBufferAge() override { return bufferAge; }
    int bufferAge{1};
  };

  class CDepthWindow : public CTestAnimatedWindow
  {
  public:
    CDepthWindow() : CTestAnimatedWindow(WINDOW_HOME, true) {}
    void AssignDepth() override
    {
      ++assignments;
      layer = CServiceBroker::GetWinSystem()->GetGfxContext().GetDepth();
    }
    void ClearBackground() override {}
    void DoRender() override
    {
      ++draws;
      normalized = CServiceBroker::GetWinSystem()->GetGfxContext().GetNormalizedDepth(layer);
    }
    unsigned int assignments{0};
    unsigned int draws{0};
    uint32_t layer{0};
    float normalized{0.0f};
  };

  CDepthWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  settings->m_guiSmartRedraw = false;
  settings->m_guiVisualizeDirtyRegions = false;
  settings->m_guiFrontToBackRendering = false;
  settings->m_guiAlgorithmDirtyRegions = DIRTYREGION_SOLVER_FILL_VIEWPORT_ON_CHANGE;

  struct CRegisteredWindowCleanup
  {
    CGUIWindowManager& manager;
    ~CRegisteredWindowCleanup()
    {
      if (manager.GetWindow(WINDOW_HOME))
        manager.Remove(WINDOW_HOME);
    }
  } cleanup{manager};

  auto* window = new CDepthWindow();
  ASSERT_TRUE(manager.Add(window));
  manager.ActivateWindow(WINDOW_HOME);
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_HOME);

  manager.Process(1);
  ASSERT_TRUE(window->HasProcessed());
  ASSERT_TRUE(window->CanRetainGuiOnlyControl());
  // Ignore any eager work during initial invalidation. Every subsequent
  // qualified Process pass must leave the assignment count unchanged.
  const auto initial = window->assignments;
  manager.Process(2);
  manager.Process(3);
  manager.Process(4);
  EXPECT_EQ(window->assignments, initial);

  // No tracker solver is installed in this fixture, so positive buffer age
  // and on-change rendering must produce no actual pass.
  EXPECT_FALSE(manager.Render());
  EXPECT_EQ(window->assignments, initial);
  EXPECT_EQ(window->draws, 0u);

  // Force reconstruction without another Process. Depth must be prepared
  // from a fresh range before the actual draw.
  winSystem.bufferAge = 0;
  ASSERT_TRUE(manager.Render());
  EXPECT_EQ(window->assignments, initial + 1);
  EXPECT_EQ(window->draws, 1u);
  EXPECT_EQ(window->layer, 2u);
  EXPECT_FLOAT_EQ(window->normalized, 0.0f);
  manager.AfterRender();

  manager.Process(5);
  manager.Process(6);
  EXPECT_EQ(window->assignments, initial + 1);
  ASSERT_TRUE(manager.Render());
  EXPECT_EQ(window->assignments, initial + 2);
  EXPECT_EQ(window->draws, 2u);
  EXPECT_EQ(window->layer, 2u);
  EXPECT_FLOAT_EQ(window->normalized, 0.0f);
  manager.AfterRender();

  // Unknown/custom window semantics and non-Vulkan backends retain the
  // eager lifecycle. Transitioning away from deferral resets its depth range.
  window->SetCustom(true);
  manager.Process(7);
  EXPECT_EQ(window->assignments, initial + 3);
  EXPECT_EQ(window->layer, 2u);
  ASSERT_TRUE(manager.Render());
  EXPECT_EQ(window->assignments, initial + 3);
  manager.AfterRender();
  window->SetCustom(false);
  static_cast<CTestRenderSystem*>(winSystem.GetRenderSystem())->backend = RenderBackend::OPENGL;
  manager.Process(8);
  EXPECT_EQ(window->assignments, initial + 4);
  ASSERT_TRUE(manager.Render());
  EXPECT_EQ(window->assignments, initial + 4);
  manager.AfterRender();
}

TEST(TestGUIWindowTransition, FullscreenPublicationRebuildsDepthWithoutProcessing)
{
  class CDepthWinSystem : public CTestWinSystem
  {
  public:
    CDepthWinSystem()
    {
      static_cast<CTestRenderSystem*>(GetRenderSystem())->backend = RenderBackend::VULKAN;
    }
    const std::string GetName() override { return "wayland-vulkan"; }
    int GetBufferAge() override { return 0; }
  };

  class CDepthWindow : public CTestAnimatedWindow
  {
  public:
    CDepthWindow() : CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO) {}
    void AssignDepth() override
    {
      layer = CServiceBroker::GetWinSystem()->GetGfxContext().GetDepth();
    }
    void ClearBackground() override {}
    void DoRender() override
    {
      normalized = CServiceBroker::GetWinSystem()->GetGfxContext().GetNormalizedDepth(layer);
    }
    uint32_t layer{0};
    float normalized{0.0f};
  };

  class CDepthDialog : public CGUIDialog
  {
  public:
    CDepthDialog() : CGUIDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO, "") {}
    void SetRunning(bool running) { m_active = running; }
    void AssignDepth() override
    {
      layer = CServiceBroker::GetWinSystem()->GetGfxContext().GetDepth();
    }
    void DoRender() override
    {
      normalized = CServiceBroker::GetWinSystem()->GetGfxContext().GetNormalizedDepth(layer);
    }
    uint32_t layer{0};
    float normalized{0.0f};
  };

  CDepthWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  settings->m_guiSmartRedraw = false;
  settings->m_guiVisualizeDirtyRegions = false;
  settings->m_guiFrontToBackRendering = false;
  struct CRegisteredWindowCleanup
  {
    CGUIWindowManager& manager;
    ~CRegisteredWindowCleanup()
    {
      manager.RemoveDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
      manager.Remove(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
      manager.Remove(WINDOW_FULLSCREEN_VIDEO);
    }
  } cleanup{manager};

  auto* window = new CDepthWindow();
  auto* dialog = new CDepthDialog();
  ASSERT_TRUE(manager.Add(window));
  ASSERT_TRUE(manager.Add(dialog));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  dialog->SetRunning(true);
  manager.RegisterDialog(dialog);
  for (unsigned int time = 1; time <= 4; ++time)
  {
    manager.Process(time);
    ASSERT_TRUE(manager.Render());
    manager.AfterRender();
  }
  ASSERT_TRUE(manager.HasStableVideoOsd());
  ASSERT_TRUE(window->CanRetainGuiOnlyControl());
  ASSERT_TRUE(dialog->CanRetainGuiOnlyControl());
  // No further Process call: emulate two independent subtitle / overlay
  // publications after AfterRender resets the context's allocated depth range.
  for (unsigned int publication = 0; publication < 2; ++publication)
  {
    manager.RequestGuiPublication();
    ASSERT_TRUE(manager.Render());
    EXPECT_EQ(window->layer, 2u);
    EXPECT_EQ(dialog->layer, 4u);
    EXPECT_NEAR(window->normalized, -1.0f / 3.0f, 1e-6f);
    EXPECT_NEAR(dialog->normalized, 1.0f / 3.0f, 1e-6f);
    manager.AfterRender();
  }
  dialog->SetRunning(false);
}

static void CheckGuiOnlyWindowRetention(int windowId, bool eligible)
{
  class CZeroAgeWinSystem : public CTestWinSystem
  {
  public:
    int GetBufferAge() override { return 0; }
  };

  CZeroAgeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  struct CRegisteredWindowCleanup
  {
    CGUIWindowManager& manager;
    int windowId;
    ~CRegisteredWindowCleanup()
    {
      for (const int id : {WINDOW_DIALOG_VIDEO_OSD, windowId})
      {
        if (manager.GetWindow(id))
          manager.Remove(id);
      }
    }
  } cleanup{manager, windowId};

  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }

  auto* window = new CTestAnimatedWindow(windowId, eligible);
  auto* osd = new CTestRunningDialog(WINDOW_DIALOG_VIDEO_OSD);

  ASSERT_TRUE(manager.Add(window));
  ASSERT_TRUE(manager.Add(osd));

  manager.ActivateWindow(windowId);
  ASSERT_EQ(manager.GetActiveWindow(), windowId);

  // An unprocessed or newly activated window cannot qualify.
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }

  unsigned int currentTime = 1;

  const auto settleWindow = [&]()
  {
    CDirtyRegionList regions;

    for (unsigned int i = 0; i < 4; ++i)
      window->DoProcess(currentTime++, regions);

    ASSERT_TRUE(window->HasProcessed());
    ASSERT_TRUE(manager.Render());

    for (unsigned int i = 0; i < 4 && window->IsControlDirty(); ++i)
      window->DoProcess(currentTime++, regions);

    ASSERT_FALSE(window->IsControlDirty());
    ASSERT_FALSE(manager.HasPendingInvalidation());
    ASSERT_FALSE(manager.HasDirtyRegions());
  };

  settleWindow();
  ASSERT_EQ(manager.CanRetainGuiOnlyWindow(), eligible);
  if (windowId == WINDOW_HOME)
  {
    EXPECT_EQ(manager.HasUnrenderedGuiChanges(), !eligible)
        << "Home must qualify its own active composition without a fullscreen window";
  }
  if (!eligible)
    return;

  // Dormant OSD dirtiness is irrelevant to the active window composition.
  osd->MarkDirtyRegion();
  ASSERT_TRUE(osd->IsControlDirty());
  ASSERT_FALSE(osd->IsDialogRunning());

  EXPECT_TRUE(manager.CanRetainGuiOnlyWindow());
  EXPECT_TRUE(osd->IsControlDirty());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_FALSE(manager.HasUnrenderedGuiChanges());
  }

  // Dirty state appearing after Process must reject reuse.
  window->MarkDirtyRegion();
  ASSERT_TRUE(window->IsControlDirty());
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }

  settleWindow();
  ASSERT_TRUE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_FALSE(manager.HasUnrenderedGuiChanges());
  }

  // SetInvalid may arrive after Process without setting the dirty-state bit.
  window->SetInvalid();
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }
  settleWindow();
  ASSERT_TRUE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_FALSE(manager.HasUnrenderedGuiChanges());
  }

  window->SetCustom(true);
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }
  window->SetCustom(false);
  EXPECT_TRUE(manager.CanRetainGuiOnlyWindow());

  // Explicit invalidation remains an independent obligation.
  manager.MarkDirty();
  EXPECT_TRUE(manager.HasPendingInvalidation());
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }

  settleWindow();
  ASSERT_TRUE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_FALSE(manager.HasUnrenderedGuiChanges());
  }

  // Dialog admission must invalidate the previous composition.
  manager.RegisterDialog(osd);
  osd->SetRunning(true);

  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }

  osd->SetRunning(false);
  manager.RemoveDialog(WINDOW_DIALOG_VIDEO_OSD);

  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }

  settleWindow();
  EXPECT_TRUE(manager.CanRetainGuiOnlyWindow());

  manager.Remove(WINDOW_DIALOG_VIDEO_OSD);
  manager.Remove(windowId);

  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  if (windowId == WINDOW_HOME)
  {
    EXPECT_TRUE(manager.HasUnrenderedGuiChanges());
  }
}

TEST(TestGUIWindowTransition, FullscreenMaintenanceRejectsDirtyAndDialogWork)
{
  class CZeroAgeWinSystem : public CTestWinSystem
  {
  public:
    CZeroAgeWinSystem()
    {
      static_cast<CTestRenderSystem*>(GetRenderSystem())->backend = RenderBackend::VULKAN;
    }
    const std::string GetName() override { return "wayland-vulkan"; }
    int GetBufferAge() override { return bufferAge; }
    int bufferAge{0};
  };

  class CActiveInfoDialog : public CGUIDialog
  {
  public:
    CActiveInfoDialog() : CGUIDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO, "") {}
    void SetRunning(bool running) { m_active = running; }
  };

  CZeroAgeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  auto* osd = new CTestRunningDialog(WINDOW_DIALOG_VIDEO_OSD);
  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(osd));
  auto* info = new CActiveInfoDialog();
  ASSERT_TRUE(manager.Add(info));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());

  unsigned int currentTime = 1;
  const auto settle = [&]()
  {
    for (unsigned int i = 0; i < 4; ++i)
    {
      manager.Process(currentTime++);
      ASSERT_TRUE(manager.Render());
    }
    manager.Process(currentTime++);
    ASSERT_TRUE(manager.CanDeferFullscreenVideoProcessing());
  };
  settle();
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing(true));
  EXPECT_FALSE(manager.HasStableVideoOsd());

  // Ordinary fullscreen controls remain settled across a publication-only
  // request and actual zero-age reconstruction, just as Process Info does.
  manager.RequestGuiPublication();
  ASSERT_TRUE(manager.HasPendingGuiPublication());
  EXPECT_TRUE(manager.CanDeferFullscreenVideoProcessing());
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  EXPECT_FALSE(manager.HasPendingGuiPublication());
  EXPECT_TRUE(manager.CanDeferFullscreenVideoProcessing());

  fullscreen->SetInvalid();
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  manager.Process(currentTime++);
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  EXPECT_FALSE(manager.HasDirtyRegions())
      << "An admitted full native redraw must consume the processed dirty list";
  settle();
  manager.MarkDirty();
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  settle();
  manager.RegisterDialog(osd);
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  manager.RemoveDialog(WINDOW_DIALOG_VIDEO_OSD);
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  settle();

  // Opening Process Info does not grant immediate maintenance authority.
  info->SetRunning(true);
  manager.RegisterDialog(info);
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());

  // A clean, processed information dialog shares the same processing
  // contract as ordinary fullscreen, independently of rendering history.
  settle();
  ASSERT_TRUE(manager.CanDeferFullscreenVideoProcessing(true));
  EXPECT_TRUE(manager.HasStableVideoOsd());
  EXPECT_EQ(manager.GetTopmostDialog(), WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  EXPECT_TRUE(manager.CanObserveRetainedVideoComposition(false));
  EXPECT_TRUE(manager.CanObserveRetainedVideoComposition(true));

  // A forced zero-age reconstruction of already processed content needs no
  // global invalidation (for example, a new subtitle publication).
  ASSERT_FALSE(manager.HasPendingInvalidation());
  ASSERT_FALSE(fullscreen->IsControlDirty());
  ASSERT_FALSE(info->IsControlDirty());
  manager.RequestGuiPublication();
  manager.RequestGuiPublication();
  ASSERT_TRUE(manager.HasPendingGuiPublication());
  EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(true));
  EXPECT_FALSE(manager.HasPendingInvalidation());
  EXPECT_FALSE(fullscreen->IsControlDirty());
  EXPECT_FALSE(info->IsControlDirty());
  // Processing is not publication admission and cannot consume this request.
  manager.Process(currentTime++);
  EXPECT_TRUE(manager.HasPendingGuiPublication());
  EXPECT_TRUE(manager.CanDeferFullscreenVideoProcessing());
  ASSERT_TRUE(manager.Render());
  manager.AfterRender();
  EXPECT_FALSE(manager.HasPendingGuiPublication());
  EXPECT_FALSE(manager.HasPendingInvalidation());
  EXPECT_FALSE(fullscreen->IsControlDirty());
  EXPECT_FALSE(info->IsControlDirty());
  EXPECT_TRUE(manager.CanDeferFullscreenVideoProcessing());

  // A partial redraw backend must retain the old dirty-region notification.
  winSystem.bufferAge = 1;
  manager.RequestGuiPublication();
  EXPECT_FALSE(manager.HasPendingGuiPublication());
  EXPECT_TRUE(manager.HasPendingInvalidation());
  winSystem.bufferAge = 0;
  settle();

  // New dialog work must invalidate that authority.
  info->SetInvalid();
  // Lifecycle stability alone is not current processing authority.
  EXPECT_TRUE(manager.HasStableVideoOsd());
  EXPECT_TRUE(manager.CanObserveRetainedVideoComposition(false));
  EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(true));
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing(true));
  settle();
  EXPECT_TRUE(manager.CanDeferFullscreenVideoProcessing(true));
  EXPECT_TRUE(manager.CanObserveRetainedVideoComposition(true));
  manager.MarkDirty();
  EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(true));
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  settle();

  // The ordinary interactive OSD remains outside this contract.
  osd->SetRunning(true);
  manager.RegisterDialog(osd);
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  osd->SetRunning(false);
  manager.RemoveDialog(WINDOW_DIALOG_VIDEO_OSD);
  settle();

  // Closing the information dialog retains the independent invalidation.
  info->SetRunning(false);
  manager.RemoveDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(true));
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  settle();
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing(true));
  EXPECT_TRUE(manager.CanObserveRetainedVideoComposition(true));

  manager.Remove(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  settle();

  // A registry change invalidates the processing snapshot independently of
  // whether the newly registered window is visible.
  ASSERT_TRUE(manager.Add(new CTestAnimatedWindow(5496)));
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  manager.Remove(5496);
  manager.Remove(WINDOW_DIALOG_VIDEO_OSD);
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
}

TEST(TestGUIWindowTransition, GuiOnlyHomeRetentionRequiresSettledContent)
{
  CheckGuiOnlyWindowRetention(WINDOW_HOME, true);
}

TEST(TestGUIWindowTransition, GuiOnlyPlayerSettingsRetentionRequiresSettledContent)
{
  CheckGuiOnlyWindowRetention(WINDOW_SETTINGS_PLAYER, true);
}

TEST(TestGUIWindowTransition, GuiOnlySettingsMenuRetentionRequiresSettledContent)
{
  CheckGuiOnlyWindowRetention(WINDOW_SETTINGS_MENU, true);
}

TEST(TestGUIWindowTransition, GuiOnlySystemSettingsRetentionRequiresSettledContent)
{
  CheckGuiOnlyWindowRetention(WINDOW_SETTINGS_SYSTEM, true);
}

TEST(TestGUIWindowTransition, CertifiedSettledGuiWaitPreservesActiveAndMaintenanceBounds)
{
  using KODI::APPLICATION::SettledGuiWaitBoundMs;
  EXPECT_FLOAT_EQ(SettledGuiWaitBoundMs(1.0f, false, true, 144.0f), 1.0f);
  EXPECT_FLOAT_EQ(SettledGuiWaitBoundMs(6.0f, false, false, 144.0f), 6.0f);
  EXPECT_FLOAT_EQ(SettledGuiWaitBoundMs(1.0f, true, true, 144.0f), 1000.0f / 144.0f);
  EXPECT_FLOAT_EQ(SettledGuiWaitBoundMs(1.0f, true, true, 240.0f), 1000.0f / 240.0f);
  EXPECT_FLOAT_EQ(SettledGuiWaitBoundMs(1.0f, true, true, 30.0f), 1000.0f / 60.0f);
  EXPECT_FLOAT_EQ(SettledGuiWaitBoundMs(1.0f, true, true, 0.0f), 1.0f);
  EXPECT_FLOAT_EQ(SettledGuiWaitBoundMs(1.0f, true, false, 144.0f), 1000.0f / 60.0f);
}

TEST(TestGUIWindowTransition, GuiOnlyVideoLibraryRetentionRequiresSettledContent)
{
  CheckGuiOnlyWindowRetention(WINDOW_VIDEO_NAV, true);
}

TEST(TestGUIWindowTransition, GuiOnlyUnqualifiedWindowCannotRetainEvenWhenSettled)
{
  CheckGuiOnlyWindowRetention(5499, false);
}

TEST(TestGUIWindowTransition, GuiOnlyQualifiedWindowDoesNotRequireKnownId)
{
  CheckGuiOnlyWindowRetention(5499, true);
}

TEST(TestGUIWindowTransition, GuiOnlyKnownIdDoesNotQualifyUnknownImplementation)
{
  CheckGuiOnlyWindowRetention(WINDOW_HOME, false);
}

TEST(TestGUIWindowTransition, GuiOnlyControlTreeRejectsExternalAndUnprocessedContent)
{
  class CRetentionControl : public CGUIControl
  {
  public:
    explicit CRetentionControl(GUICONTROLTYPES type) { ControlType = type; }
    CRetentionControl* Clone() const override { return new CRetentionControl(*this); }
    void SetProcessedForTest()
    {
      m_hasProcessed = true;
      m_bInvalidated = false;
    }
  };

  CRetentionControl label(CGUIControl::GUICONTROL_LABEL);
  EXPECT_FALSE(label.CanRetainGuiOnlyControl());
  EXPECT_TRUE(label.CanRetainGuiOnlyControl(true));
  label.SetProcessedForTest();
  EXPECT_TRUE(label.CanRetainGuiOnlyControl());
  label.SetInvalid();
  EXPECT_FALSE(label.CanRetainGuiOnlyControl());

  CRetentionControl video(CGUIControl::GUICONTROL_VIDEO);
  video.SetProcessedForTest();
  EXPECT_FALSE(video.CanRetainGuiOnlyControl());
  video.SetVisible(false);
  EXPECT_TRUE(video.CanRetainGuiOnlyControl());
  EXPECT_FALSE(video.CanRetainGuiOnlyControl(true));

  CRetentionControl unknown(CGUIControl::GUICONTROL_UNKNOWN);
  unknown.SetProcessedForTest();
  EXPECT_FALSE(unknown.CanRetainGuiOnlyControl());

  // Nested, anonymous controls must be checked even when absent from the ID lookup.
  CGUIControlGroup group;
  auto* nested = new CGUIControlGroup;
  group.AddControl(nested);
  nested->AddControl(new CRetentionControl(CGUIControl::GUICONTROL_LABEL));
  EXPECT_TRUE(group.CanRetainGuiOnlyControl(true));
  nested->AddControl(new CRetentionControl(CGUIControl::GUICONTROL_RENDERADDON));
  EXPECT_FALSE(group.CanRetainGuiOnlyControl(true));
  group.SetVisible(false);
  EXPECT_FALSE(group.CanRetainGuiOnlyControl());
}


TEST(TestGUIFontScroll, InitialDelayOnlyInvalidatesScrollingModeTransition)
{
  using namespace std::chrono_literals;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);

  CGUIFont font("test", 0, 0, 0, 1.0f, 1.0f, nullptr);
  const vecText text{'A'};
  const CScrollInfo::Clock::time_point start{};

  for (const int speed : {60, -60})
  {
    for (const auto interval : {7ms, 16ms, 100ms, 500ms})
    {
      SCOPED_TRACE(speed);
      SCOPED_TRACE(interval.count());
      CScrollInfo scroll(CScrollInfo::defaultWait, 0, speed);
      const float initialPosition = scroll.m_pixelPos;
      const auto deadline = start + CScrollInfo::defaultWait;

      EXPECT_TRUE(scroll.IsWaiting());
      EXPECT_FALSE(scroll.GetWaitDeadline().has_value());
      for (auto now = start; now < deadline; now += interval)
      {
        EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, now));
        EXPECT_TRUE(scroll.IsWaiting());
        ASSERT_TRUE(scroll.GetWaitDeadline().has_value());
        EXPECT_EQ(deadline, *scroll.GetWaitDeadline());
        EXPECT_FLOAT_EQ(initialPosition, scroll.m_pixelPos);
      }

      EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, deadline - 1ms));
      // The exact deadline changes the font's rendering mode, not its position.
      EXPECT_TRUE(font.UpdateScrollInfo(text, scroll, deadline));
      EXPECT_FALSE(scroll.IsWaiting());
      EXPECT_FALSE(scroll.GetWaitDeadline().has_value());
      EXPECT_FLOAT_EQ(initialPosition, scroll.m_pixelPos);

      // Supply measured-width equivalents without requiring a GPU font.
      scroll.m_widthValid = true;
      scroll.m_textWidth = 80.0f;
      scroll.m_totalWidth = 100.0f;
      EXPECT_TRUE(font.UpdateScrollInfo(text, scroll, deadline + interval));
      EXPECT_GT(scroll.m_pixelPos, initialPosition);
    }
  }
}

TEST(TestGUIFontScroll, RepeatedProcessingAtSameTimeDoesNotConsumeDelay)
{
  using namespace std::chrono_literals;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CGUIFont font("test", 0, 0, 0, 1.0f, 1.0f, nullptr);
  const vecText text{'A'};
  CScrollInfo scroll(50ms, 0, 60);
  const CScrollInfo::Clock::time_point start{};

  for (int i = 0; i < 100; ++i)
    EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start));

  EXPECT_TRUE(scroll.IsWaiting());
  ASSERT_TRUE(scroll.GetWaitDeadline().has_value());
  EXPECT_EQ(start + 50ms, *scroll.GetWaitDeadline());
  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start + 49ms));
  EXPECT_TRUE(font.UpdateScrollInfo(text, scroll, start + 50ms));
  EXPECT_FLOAT_EQ(0.0f, scroll.m_pixelPos);
}

TEST(TestGUIFontScroll, LateProcessingCompletesDelayWithoutCatchupMovement)
{
  using namespace std::chrono_literals;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CGUIFont font("test", 0, 0, 0, 1.0f, 1.0f, nullptr);
  const vecText text{'A'};
  CScrollInfo scroll(50ms, 4, 60);
  const CScrollInfo::Clock::time_point start{};

  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start));
  EXPECT_TRUE(font.UpdateScrollInfo(text, scroll, start + 5s));
  EXPECT_FALSE(scroll.IsWaiting());
  EXPECT_FLOAT_EQ(-4.0f, scroll.m_pixelPos);
  scroll.m_widthValid = true;
  scroll.m_textWidth = 80.0f;
  scroll.m_totalWidth = 100.0f;
  EXPECT_TRUE(font.UpdateScrollInfo(text, scroll, start + 5s + 16ms));
  EXPECT_NEAR(-3.0f, scroll.m_pixelPos, 0.001f);
}

TEST(TestGUIFontScroll, ResetRearmsDelayOnFirstEligibleUpdate)
{
  using namespace std::chrono_literals;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CGUIFont font("test", 0, 0, 0, 1.0f, 1.0f, nullptr);
  const vecText text{'A'};
  CScrollInfo scroll(50ms, 4, 60);
  const CScrollInfo::Clock::time_point start{};

  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start));
  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start + 25ms));
  scroll.Reset();
  EXPECT_TRUE(scroll.IsWaiting());
  EXPECT_FALSE(scroll.GetWaitDeadline().has_value());
  EXPECT_FLOAT_EQ(-4.0f, scroll.m_pixelPos);

  const auto restart = start + 10s;
  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, restart));
  ASSERT_TRUE(scroll.GetWaitDeadline().has_value());
  EXPECT_EQ(restart + 50ms, *scroll.GetWaitDeadline());
  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, restart + 49ms));
  EXPECT_TRUE(font.UpdateScrollInfo(text, scroll, restart + 50ms));
  scroll.Reset();
  EXPECT_TRUE(scroll.IsWaiting());
  EXPECT_FALSE(scroll.GetWaitDeadline().has_value());
}

TEST(TestGUIFontScroll, StationaryTextDoesNotInvalidateDuringScrollDelay)
{
  using namespace std::chrono_literals;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);

  CGUIFont font("test", 0, 0, 0, 1.0f, 1.0f, nullptr);
  const vecText text{'A'};
  CScrollInfo scroll(50ms, 0, 60);
  scroll.SetSpeed(0);
  const CScrollInfo::Clock::time_point start{};

  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start));
  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start + 49ms));
  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start + 50ms));
  EXPECT_FALSE(scroll.IsWaiting());
  EXPECT_FALSE(scroll.GetWaitDeadline().has_value());

  scroll.m_widthValid = true;
  scroll.m_textWidth = 80.0f;
  scroll.m_totalWidth = 100.0f;
  EXPECT_FALSE(font.UpdateScrollInfo(text, scroll, start + 100ms));
  EXPECT_FLOAT_EQ(0.0f, scroll.m_pixelPos);
}

TEST(TestGUIFontScroll, ZeroDelayStartsMovingWithoutArmingDeadline)
{
  using namespace std::chrono_literals;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CGUIFont font("test", 0, 0, 0, 1.0f, 1.0f, nullptr);
  const vecText text{'A'};
  CScrollInfo scroll(0ms, 0, 60);
  scroll.m_widthValid = true;
  scroll.m_textWidth = 80.0f;
  scroll.m_totalWidth = 100.0f;
  const CScrollInfo::Clock::time_point start{};

  EXPECT_FALSE(scroll.IsWaiting());
  EXPECT_FALSE(scroll.GetWaitDeadline().has_value());
  EXPECT_TRUE(font.UpdateScrollInfo(text, scroll, start));
  EXPECT_GT(scroll.m_pixelPos, 0.0f);
  scroll.Reset();
  EXPECT_FALSE(scroll.IsWaiting());
  EXPECT_FALSE(scroll.GetWaitDeadline().has_value());
}

// Inject an admitted job without running the real image decoder or job scheduler.
// The callback, publication, wake and consumer lookup are all production paths.
class CGUILargeTextureManagerTestAccess
{
public:
  static void Admit(CGUILargeTextureManager& manager, unsigned int jobID, const std::string& path)
  {
    std::unique_lock lock(manager.m_listSection);
    manager.m_queued.emplace_back(
        jobID, new CGUILargeTextureManager::CLargeTexture(path, 0, 0, CAspectRatio::CENTER));
  }
};

namespace
{
// Keep the event job service alive until all local GUI information sources
// and their queues have been destroyed. Do not replace an existing service.
class CScopedGuiJobManagerRegistration
{
public:
  CScopedGuiJobManagerRegistration()
  {
    if (!CServiceBroker::GetJobManager())
    {
      CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
      m_registered = true;
    }
  }
  ~CScopedGuiJobManagerRegistration()
  {
    if (m_registered)
    {
      CServiceBroker::GetJobManager()->CancelJobs();
      CServiceBroker::UnregisterJobManager();
    }
  }

private:
  bool m_registered{false};
};

class CScopedImageWakePort
{
public:
  CScopedImageWakePort() { CServiceBroker::RegisterAppPort(current); }
  ~CScopedImageWakePort()
  {
    CServiceBroker::RegisterAppPort(std::move(previous));
    current->Close();
  }

  std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
  std::shared_ptr<CAppInboundProtocol> current{std::make_shared<CAppInboundProtocol>(g_application)};
};

class CImageWakeTestTexture final : public CTexture
{
public:
  void CreateTextureObject() override {}
  void DestroyTextureObject() override {}
  void LoadToGPU() override {}
  void BindToUnit(unsigned int unit) override {}
};

class CImageWakeTestGUITexture final : public CGUITexture
{
public:
  CImageWakeTestGUITexture(float x,
                           float y,
                           float width,
                           float height,
                           const CTextureInfo& texture)
    : CGUITexture(x, y, width, height, texture)
  {
  }

  CGUITexture* Clone() const override
  {
    return new CImageWakeTestGUITexture(*this);
  }

protected:
  void Begin(KODI::UTILS::COLOR::Color) override {}
  void Draw(float*, float*, float*, const CRect&, const CRect&, int) override {}
  void End() override {}
};
} // namespace

TEST(TestGUIWindowTransition, RetainedOwnerServicesOnlyActionableFrameMoves)
{
  class CNativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return native; }
    const std::string GetName() override { return native ? "wayland-vulkan" : "test"; }
    bool native{true};
  };
  class CFrameMoveDialog : public CTestRunningDialog
  {
  public:
    CFrameMoveDialog(int id, bool required) : CTestRunningDialog(id), m_required(required) {}
    bool NeedsFrameMoveDuringDeferredProcessing() const override { return m_required; }
    void FrameMove() override { ++moves; }
    int moves{};

  private:
    bool m_required;
  };

  CNativeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  auto* retained = new CFrameMoveDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO, false);
  auto* dynamic = new CFrameMoveDialog(WINDOW_DIALOG_SEEK_BAR, true);
  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(retained));
  ASSERT_TRUE(manager.Add(dynamic));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  manager.RegisterDialog(retained);
  retained->SetRunning(true);
  manager.RegisterDialog(dynamic);
  dynamic->SetRunning(true);
  fullscreen->SetRequiresFrameMove(false);

  manager.ServiceOwnerFrameMove(true);
  EXPECT_EQ(fullscreen->FrameMoves(), 0);
  EXPECT_EQ(retained->moves, 0);
  EXPECT_EQ(dynamic->moves, 1);
  fullscreen->SetRequiresFrameMove(true);
  manager.ServiceOwnerFrameMove(true);
  EXPECT_EQ(fullscreen->FrameMoves(), 1);
  EXPECT_EQ(retained->moves, 0);
  EXPECT_EQ(dynamic->moves, 2);

  // Losing the retained observation or leaving the native backend restores the
  // complete compatibility contract, regardless of per-window opt-in.
  fullscreen->SetRequiresFrameMove(false);
  manager.ServiceOwnerFrameMove(false);
  manager.FrameMove();
  winSystem.native = false;
  manager.ServiceOwnerFrameMove(true);
  EXPECT_EQ(fullscreen->FrameMoves(), 4);
  EXPECT_EQ(retained->moves, 3);
  EXPECT_EQ(dynamic->moves, 5);
  manager.Remove(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  manager.Remove(WINDOW_DIALOG_SEEK_BAR);
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
}

TEST(TestGUIWindowTransition, RetainedOwnerDrainsQueuedDeletionWithoutWindowTraversal)
{
  class CNativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
    const std::string GetName() override { return "wayland-vulkan"; }
  };
  class CDeletedWindow : public CGUIWindow
  {
  public:
    CDeletedWindow(int id, int& releases) : CGUIWindow(id, ""), m_releases(releases) {}
    void FreeResources(bool force) override
    {
      ++m_releases;
      CGUIWindow::FreeResources(force);
    }

  private:
    int& m_releases;
  };

  CNativeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  int releases = 0;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(new CDeletedWindow(5901, releases)));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  fullscreen->SetRequiresFrameMove(false);

  const auto generation = port.current->WorkAvailable().SnapshotGuiWork();
  manager.Delete(5901);
  EXPECT_EQ(releases, 0);
  EXPECT_NE(port.current->WorkAvailable().SnapshotGuiWork(), generation);
  manager.ServiceOwnerFrameMove(true);
  EXPECT_EQ(releases, 1);
  EXPECT_EQ(fullscreen->FrameMoves(), 0);
  manager.ServiceOwnerFrameMove(true);
  EXPECT_EQ(releases, 1);
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
}

TEST(TestGUIWindowTransition, NativeOwnerCloseContinuationSurvivesRetainedProcessing)
{
  class CNativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
    const std::string GetName() override { return "wayland-vulkan"; }
  };
  CNativeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  auto* target = new CTestAnimatedWindow(5902);
  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(target));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  fullscreen->SetRequiresFrameMove(false);
  manager.ActivateWindow(5902);
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_FULLSCREEN_VIDEO);
  manager.ServiceOwnerFrameMove(true);
  EXPECT_EQ(fullscreen->FrameMoves(), 1);
  EXPECT_EQ(manager.GetActiveWindow(), WINDOW_FULLSCREEN_VIDEO);
  const auto generation = port.current->WorkAvailable().SnapshotGuiWork();
  manager.AfterRender();
  EXPECT_NE(port.current->WorkAvailable().SnapshotGuiWork(), generation);
  manager.ServiceOwnerFrameMove(true);
  EXPECT_EQ(manager.GetActiveWindow(), 5902);
  EXPECT_EQ(target->Initializations(), 1);
  manager.ServiceOwnerFrameMove(true);
  EXPECT_EQ(target->Initializations(), 1);
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
  manager.Remove(5902);
}

TEST(TestGUILargeTextureWake, SuccessfulCompletionPublishesImageAndWakesOwner)
{
  using namespace std::chrono_literals;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CScopedImageWakePort port;
  CGUILargeTextureManager manager;
  const std::string path = "wake-test-success";
  CImageLoader loader(path, 0, 0, CAspectRatio::CENTER, false);
  loader.m_texture = std::make_unique<CImageWakeTestTexture>();
  const auto* expected = loader.m_texture.get();
  CGUILargeTextureManagerTestAccess::Admit(manager, 1, path);
  CTextureArray image;
  EXPECT_TRUE(manager.GetImage(path, image, 0, 0, CAspectRatio::CENTER, false));
  EXPECT_EQ(0u, image.size());

  const auto before = port.current->WorkAvailable().Snapshot();
  std::thread producer([&] { manager.OnJobComplete(1, true, &loader); });
  const bool notified = port.current->WorkAvailable().WaitForChangeFor(before, 1s);
  // Observe publication from the owner side as soon as the wait returns.
  EXPECT_TRUE(manager.GetImage(path, image, 0, 0, CAspectRatio::CENTER, false));
  EXPECT_EQ(1u, image.size());
  if (image.size() == 1)
  {
    EXPECT_EQ(expected, image.m_textures.front().get());
  }
  producer.join();
  EXPECT_TRUE(notified);
  EXPECT_EQ(before + 1, port.current->WorkAvailable().Snapshot());
  EXPECT_EQ(nullptr, loader.m_texture.get());
  manager.ReleaseImage(path, 0, 0, CAspectRatio::CENTER, true);
}

TEST(TestGUILargeTextureWake, FailedCompletionPublishesFailureAndWakesOwner)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CScopedImageWakePort port;
  CGUILargeTextureManager manager;
  const std::string path = "wake-test-failure";
  CImageLoader loader(path, 0, 0, CAspectRatio::CENTER, false);
  CGUILargeTextureManagerTestAccess::Admit(manager, 2, path);
  CTextureArray image;
  EXPECT_TRUE(manager.GetImage(path, image, 0, 0, CAspectRatio::CENTER, false));
  const auto before = port.current->WorkAvailable().Snapshot();
  manager.OnJobComplete(2, false, &loader);
  EXPECT_EQ(before + 1, port.current->WorkAvailable().Snapshot());
  EXPECT_FALSE(manager.GetImage(path, image, 0, 0, CAspectRatio::CENTER, false));
  EXPECT_EQ(0u, image.size());

  manager.OnJobComplete(2, false, &loader); // Already consumed, no second wake.
  EXPECT_EQ(before + 1, port.current->WorkAvailable().Snapshot());
  manager.ReleaseImage(path, 0, 0, CAspectRatio::CENTER, true);
}

TEST(TestGUILargeTextureWake, UnknownCompletionDoesNotWakeOwner)
{
  CScopedImageWakePort port;
  CGUILargeTextureManager manager;
  CImageLoader loader("wake-test-stale", 0, 0, CAspectRatio::CENTER, false);
  const auto before = port.current->WorkAvailable().Snapshot();
  manager.OnJobComplete(99, false, &loader);
  EXPECT_EQ(before, port.current->WorkAvailable().Snapshot());
}

TEST(TestGUIProcessingObservation, FontReportsEarliestDeadlineAndThenCadence)
{
  using namespace std::chrono_literals;
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CGUIFont font("test", 0, 0, 0, 1.0f, 1.0f, nullptr);
  const vecText text{'A'};
  const CScrollInfo::Clock::time_point start{};
  CScrollInfo later(100ms, 0, 60);
  CScrollInfo earlier(50ms, 0, 60);

  {
    GUIProcessingObservationScope pass;
    EXPECT_FALSE(font.UpdateScrollInfo(text, later, start));
    EXPECT_FALSE(font.UpdateScrollInfo(text, earlier, start));
    EXPECT_FALSE(font.UpdateScrollInfo(text, later, start + 1ms));
    const auto observed = pass.GetObservation();
    ASSERT_TRUE(observed.earliestDeadline);
    EXPECT_EQ(start + 50ms, *observed.earliestDeadline);
    EXPECT_FALSE(observed.requiresCadence);
    EXPECT_FALSE(observed.skippedOrNestedTraversal);
  }
  {
    GUIProcessingObservationScope pass;
    EXPECT_TRUE(font.UpdateScrollInfo(text, earlier, start + 50ms));
    EXPECT_FALSE(font.UpdateScrollInfo(text, later, start + 50ms));
    const auto observed = pass.GetObservation();
    ASSERT_TRUE(observed.earliestDeadline);
    EXPECT_EQ(start + 100ms, *observed.earliestDeadline);
    EXPECT_TRUE(observed.requiresCadence);
  }
  {
    GUIProcessingObservationScope pass;
    earlier.m_widthValid = true;
    earlier.m_textWidth = 80.0f;
    earlier.m_totalWidth = 100.0f;
    font.UpdateScrollInfo(text, earlier, start + 51ms);
    EXPECT_TRUE(pass.GetObservation().requiresCadence);
    EXPECT_FALSE(pass.GetObservation().earliestDeadline);
  }
}

TEST(TestGUIProcessingObservation, NestedAndOffThreadObservationsAreIsolated)
{
  using namespace std::chrono_literals;
  using KODI::GUILIB::GUIProcessingObservation;
  using KODI::GUILIB::GUIProcessingObservationScope;
  const GUIProcessingObservation::Clock::time_point start{};
  GUIProcessingObservationScope outer;
  GUIProcessingObservationScope::ObserveDeadline(start + 100ms);
  {
    GUIProcessingObservationScope inner;
    GUIProcessingObservationScope::ObserveDeadline(start + 10ms);
    GUIProcessingObservationScope::ObserveCadence();
    const auto observed = inner.GetObservation();
    ASSERT_TRUE(observed.earliestDeadline);
    EXPECT_EQ(start + 10ms, *observed.earliestDeadline);
    EXPECT_TRUE(observed.requiresCadence);
    EXPECT_TRUE(observed.skippedOrNestedTraversal);
  }
  std::thread worker([&]()
  {
    GUIProcessingObservationScope::ObserveDeadline(start);
    GUIProcessingObservationScope::ObserveCadence();
  });
  worker.join();
  GUIProcessingObservationScope::ObserveDeadline(start + 80ms);
  const auto observed = outer.GetObservation();
  ASSERT_TRUE(observed.earliestDeadline);
  EXPECT_EQ(start + 80ms, *observed.earliestDeadline);
  EXPECT_FALSE(observed.requiresCadence);
  EXPECT_TRUE(observed.skippedOrNestedTraversal);
}

TEST(TestGUIProcessingObservation, UnanimatedControlResetsTransformWithoutReadingGeometry)
{
  class CGeometryCountingControl : public CUnfocusableControl
  {
  public:
    CGeometryCountingControl() : CUnfocusableControl(WINDOW_ID, CHILD_ID) {}

    float GetXPosition() const override
    {
      ++geometryReads;
      return CUnfocusableControl::GetXPosition();
    }
    float GetYPosition() const override
    {
      ++geometryReads;
      return CUnfocusableControl::GetYPosition();
    }
    float GetWidth() const override
    {
      ++geometryReads;
      return CUnfocusableControl::GetWidth();
    }
    float GetHeight() const override
    {
      ++geometryReads;
      return CUnfocusableControl::GetHeight();
    }
    bool AdvanceAnimation(unsigned int time) { return Animate(time); }
    void SeedTransform()
    {
      m_transform.SetFader(0.2f);
      m_transform.depth = 12;
    }
    const TransformMatrix& Transform() const { return m_transform; }

    mutable unsigned int geometryReads{0};
  };

  CGeometryCountingControl control;
  control.SeedTransform();
  EXPECT_FALSE(control.AdvanceAnimation(1));
  EXPECT_EQ(control.geometryReads, 0u);
  EXPECT_TRUE(control.Transform() == TransformMatrix{});

  control.SetAnimations({CAnimation::CreateFader(100.0f, 50.0f, 50, 100, ANIM_TYPE_FOCUS)});
  control.QueueAnimation(ANIM_TYPE_FOCUS);
  control.AdvanceAnimation(2);
  EXPECT_EQ(control.geometryReads, 4u);

  control.SetAnimations({});
  control.SeedTransform();
  control.geometryReads = 0;
  EXPECT_FALSE(control.AdvanceAnimation(3));
  EXPECT_EQ(control.geometryReads, 0u);
  EXPECT_TRUE(control.Transform() == TransformMatrix{});
}

TEST(TestGUIProcessingObservation, GroupPublishesChildUnionWithoutProjectingOwnGeometry)
{
  class CGeometryCountingGroup : public CGUIControlGroup
  {
  public:
    CGeometryCountingGroup(int parent, int id)
      : CGUIControlGroup(parent, id, 20.0f, 30.0f, 400.0f, 300.0f)
    {
    }

    CRect CalcRenderRegion() const override
    {
      ++geometryReads;
      return CGUIControlGroup::CalcRenderRegion();
    }

    mutable unsigned int geometryReads{0};
  };

  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  CGeometryCountingGroup group(WINDOW_ID, GROUP_ID);
  CDirtyRegionList regions;

  group.Process(1, regions);
  EXPECT_TRUE(group.HasProcessed());
  EXPECT_EQ(group.GetRenderRegion(), CRect{});
  EXPECT_EQ(group.geometryReads, 0u);

  auto* nested = new CGeometryCountingGroup(GROUP_ID, CHILD_ID);
  auto* child = new CUnfocusableControl(CHILD_ID, DEFAULT_CONTROL_ID);
  nested->AddControl(child);
  group.AddControl(nested);
  group.Process(2, regions);

  EXPECT_TRUE(nested->HasProcessed());
  EXPECT_TRUE(child->HasProcessed());
  EXPECT_EQ(group.GetRenderRegion(), child->GetRenderRegion());
  EXPECT_EQ(nested->GetRenderRegion(), child->GetRenderRegion());
  EXPECT_EQ(group.geometryReads, 0u);
  EXPECT_EQ(nested->geometryReads, 0u);
}

TEST(TestGUIProcessingObservation, AdaptiveExpressionsPreserveResultsAcrossReordering)
{
  // These list-item expressions require no windows or GUI service registration.
  // A standalone manager also avoids window-system-dependent GUI teardown.
  CGUIInfoManager info;
  auto any = info.Register("ListItem.IsFolder|ListItem.IsSelected", WINDOW_ID);
  auto both = info.Register("ListItem.IsFolder+ListItem.IsSelected", WINDOW_ID);
  ASSERT_TRUE(any);
  ASSERT_TRUE(both);
  ASSERT_TRUE(any->ListItemDependent());
  ASSERT_TRUE(both->ListItemDependent());

  CFileItem item;
  // Alternate decisive children repeatedly. List-dependent expressions must
  // evaluate each item even within one information cache generation.
  for (unsigned int i = 0; i < 32; ++i)
  {
    for (const auto& values : {std::pair{false, true}, std::pair{true, false},
                               std::pair{false, false}, std::pair{true, true}})
    {
      const auto [folder, selected] = values;
      item.SetFolder(folder);
      item.Select(selected);
      EXPECT_EQ(any->Get(WINDOW_ID, &item), folder || selected);
      EXPECT_EQ(both->Get(WINDOW_ID, &item), folder && selected);
    }
    info.ResetCache();
  }
}

TEST(TestGUIProcessingObservation, ControlAnimationReportsCadenceDuringDelayAndMotion)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CUnfocusableControl control(WINDOW_ID, CHILD_ID);
  auto animation = CAnimation::CreateFader(100.0f, 50.0f, 50, 100, ANIM_TYPE_FOCUS);
  animation.QueueAnimation(ANIM_PROCESS_NORMAL);
  control.SetAnimations({animation});
  // SetAnimations copies animation definitions; queue on the actual control.
  control.QueueAnimation(ANIM_TYPE_FOCUS);
  CDirtyRegionList regions;
  for (unsigned int currentTime : {1u, 26u, 76u})
  {
    GUIProcessingObservationScope pass;
    control.DoProcess(currentTime, regions);
    EXPECT_TRUE(pass.GetObservation().requiresCadence);
  }
  // Completion itself may report cadence; the subsequent settled pass must not.
  control.DoProcess(200, regions);
  GUIProcessingObservationScope settled;
  control.DoProcess(201, regions);
  EXPECT_FALSE(settled.GetObservation().requiresCadence);
}

TEST(TestGUIProcessingObservation, ManagerCollectsLiveControlsAndDoesNotReuseSkippedPass)
{
  using namespace std::chrono_literals;
  class CScrollControl : public CGUIControl
  {
  public:
    CScrollControl() : CGUIControl(WINDOW_HOME, CHILD_ID, 0.0f, 0.0f, 10.0f, 10.0f) {}
    CScrollControl* Clone() const override { return new CScrollControl(*this); }
    void Process(unsigned int currentTime, CDirtyRegionList& dirtyregions) override
    {
      CGUIFont font("test", 0, 0, 0, 1.0f, 1.0f, nullptr);
      const vecText text{'A'};
      font.UpdateScrollInfo(text, scroll, CScrollInfo::Clock::time_point{} +
                                           std::chrono::milliseconds(currentTime));
      CGUIControl::Process(currentTime, dirtyregions);
    }
    CScrollInfo scroll{100ms, 0, 60};
  };

  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  settings->m_guiSmartRedraw = false;

  struct CRegisteredWindowCleanup
  {
    CGUIWindowManager& manager;
    ~CRegisteredWindowCleanup()
    {
      if (manager.GetWindow(WINDOW_HOME))
        manager.Remove(WINDOW_HOME);
    }
  } cleanup{manager};

  auto* window = new CTestAnimatedWindow(WINDOW_HOME);
  ASSERT_TRUE(manager.Add(window));
  manager.ActivateWindow(WINDOW_HOME);
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_HOME);
  window->AddControl(new CScrollControl());

  const auto first = manager.Process(1);
  ASSERT_TRUE(first.earliestDeadline);
  EXPECT_EQ(CScrollInfo::Clock::time_point{} + 101ms, *first.earliestDeadline);
  EXPECT_FALSE(first.requiresCadence);
  for (unsigned int i = 2; i < 6 && window->IsControlDirty(); ++i)
    manager.Process(i);
  ASSERT_FALSE(window->IsControlDirty());

  settings->m_guiSmartRedraw = true;
  const auto skipped = manager.Process(6);
  EXPECT_TRUE(skipped.skippedOrNestedTraversal);
  EXPECT_FALSE(skipped.earliestDeadline);
  EXPECT_FALSE(skipped.requiresCadence);

  settings->m_guiSmartRedraw = false;
  const auto expired = manager.Process(101);
  EXPECT_FALSE(expired.earliestDeadline);
  EXPECT_TRUE(expired.requiresCadence);
}

TEST(TestGUIProcessingObservation, RunningTimersContributeAbsoluteDeadlineAndStoppedTimersDoNot)
{
  using namespace std::chrono_literals;
  using KODI::GUILIB::GUIProcessingObservation;
  using KODI::GUILIB::GUIProcessingObservationScope;
  CStopWatch timer;
  const auto before = GUIProcessingObservation::Clock::now();
  timer.StartZero();
  const auto after = GUIProcessingObservation::Clock::now();
  const auto deadline = timer.GetRunningDeadline(200ms);
  ASSERT_TRUE(deadline);
  EXPECT_GE(*deadline, before + 200ms);
  EXPECT_LE(*deadline, after + 200ms);
  {
    GUIProcessingObservationScope pass;
    GUIProcessingObservationScope::ObserveTimer(timer, 1000ms);
    GUIProcessingObservationScope::ObserveTimer(timer, 200ms);
    GUIProcessingObservationScope::ObserveTimer(timer, 200ms);
    EXPECT_EQ(deadline, pass.GetObservation().earliestDeadline);
    EXPECT_FALSE(pass.GetObservation().requiresCadence);
  }
  timer.Stop();
  {
    GUIProcessingObservationScope pass;
    GUIProcessingObservationScope::ObserveTimer(timer, 200ms);
    EXPECT_FALSE(pass.GetObservation().earliestDeadline);
  }
}

TEST(TestGUIProcessingObservation, AnimatedTextureReportsCadenceUntilFiniteLoopCompletes)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  class CAnimatedTexture : public CGUITexture
  {
  public:
    explicit CAnimatedTexture(int loops) : CGUITexture(0, 0, 1, 1, CTextureInfo{})
    {
      m_texture.m_loops = loops;
      m_texture.m_textures = {std::make_shared<CImageWakeTestTexture>(),
                              std::make_shared<CImageWakeTestTexture>()};
      m_texture.m_delays = {100, 100};
    }
    CGUITexture* Clone() const override { return nullptr; }
    using CGUITexture::UpdateAnimFrame;

  protected:
    void Begin(KODI::UTILS::COLOR::Color) override {}
    void Draw(float*, float*, float*, const CRect&, const CRect&, int) override {}
    void End() override {}
  };

  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CAnimatedTexture finite(1);
  CAnimatedTexture looping(0);
  for (unsigned int now : {1u, 50u, 101u, 201u, 301u})
  {
    {
      GUIProcessingObservationScope pass;
      finite.UpdateAnimFrame(now);
      EXPECT_EQ(now < 101u, pass.GetObservation().requiresCadence);
      EXPECT_FALSE(pass.GetObservation().earliestDeadline);
    }
    {
      GUIProcessingObservationScope pass;
      looping.UpdateAnimFrame(now);
      EXPECT_TRUE(pass.GetObservation().requiresCadence);
      EXPECT_FALSE(pass.GetObservation().earliestDeadline);
    }
  }
}

TEST(TestGUIProcessingObservation, EmptyUnloadedMultiImageDoesNotRequireCadence)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  // Exercise the actual directory observation used by CGUIMultiImage::Process,
  // without allocating GUI textures or starting asynchronous directory jobs.
  class CMultiImageObservation : public CGUIMultiImage
  {
  public:
    using CGUIMultiImage::ObserveDirectoryProcessing;
    using CGUIMultiImage::UNLOADED;
    using CGUIMultiImage::LOADING;
    using CGUIMultiImage::LOADED;
    using CGUIMultiImage::READY;
  };

  using Image = CMultiImageObservation;
  struct Case
  {
    decltype(Image::UNLOADED) state;
    bool hasPath;
    bool requiresCadence;
  };
  const Case cases[] = {{Image::UNLOADED, false, false}, {Image::UNLOADED, true, true},
                        {Image::LOADING, false, true},   {Image::LOADING, true, true},
                        {Image::LOADED, false, true},    {Image::LOADED, true, true},
                        {Image::READY, false, false},   {Image::READY, true, false}};
  for (const auto& test : cases)
  {
    GUIProcessingObservationScope pass;
    Image::ObserveDirectoryProcessing(test.state, test.hasPath);
    const auto observation = pass.GetObservation();
    EXPECT_EQ(test.requiresCadence, observation.requiresCadence);
    EXPECT_FALSE(observation.earliestDeadline);
  }
}

// Use the real Process Info open/close paths with synthetic skin loading.
// If the blocking loop regresses, close it on its first Process call instead
// of hanging the test.
TEST(TestGUIWindowTransition, PlayerProcessInfoIsModalWithoutNestedRenderLoop)
{
  class TestDialog : public CGUIDialogPlayerProcessInfo
  {
  public:
    bool loadSucceeds{true};
    bool OnMessage(CGUIMessage& message) override
    {
      if (message.GetMessage() == GUI_MSG_WINDOW_INIT)
      {
        m_windowLoaded = loadSucceeds;
        return true;
      }
      if (message.GetMessage() == GUI_MSG_WINDOW_DEINIT)
      {
        OnDeinitWindow(message.GetParam1());
        return true;
      }
      return CGUIDialogPlayerProcessInfo::OnMessage(message);
    }
  };
  class ClosingCallback : public CTestNestedRenderCallback
  {
  public:
    TestDialog* dialog{};
    void Process() override
    {
      CTestNestedRenderCallback::Process();
      dialog->Close(true);
    }
  };

  ClosingCallback callback;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  auto& manager = gui.GetWindowManager();
  manager.Initialize();
  callback.manager = &manager;
  manager.SetCallback(callback);
  auto* dialog = new TestDialog;
  ASSERT_TRUE(manager.Add(dialog));
  callback.dialog = dialog;

  dialog->Open();
  EXPECT_TRUE(dialog->IsDialogRunning());
  EXPECT_TRUE(dialog->IsModalDialog());
  EXPECT_EQ(manager.GetTopmostModalDialog(), WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  EXPECT_FALSE(manager.IsNested());
  EXPECT_EQ(callback.processCalls, 0);
  EXPECT_EQ(callback.renderCalls, 0);
  EXPECT_TRUE(dialog->OnAction(CAction(ACTION_PLAYER_PROCESS_INFO)));
  EXPECT_FALSE(dialog->IsDialogRunning());
  EXPECT_FALSE(manager.HasVisibleModalDialog());
  EXPECT_TRUE(manager.HasPendingInvalidation());

  dialog->loadSucceeds = false;
  dialog->Open();
  EXPECT_FALSE(dialog->IsDialogRunning());
  EXPECT_FALSE(manager.HasVisibleModalDialog());
  EXPECT_EQ(callback.processCalls, 0);
  manager.Remove(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
}

TEST(TestGUIProcessingObservation, CompatibilityRetainedFeedbackBound)
{
  using KODI::APPLICATION::RetainedGuiFeedbackWaitBoundMs;
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 144.0f, 50.0f, 20'000'000),
                  1000.0f / 144.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 144.0f, 50.0f, 2'000'000), 2.0f);
  EXPECT_FLOAT_EQ(RetainedGuiFeedbackWaitBoundMs(1.0f, 0.0f, 50.0f, 20'000'000), 1.0f);
}

TEST(TestGUIWindowTransition, BusyDialogRetainsOnlyActiveOrCleanupProcessing)
{
  class CTestBusyDialog : public CGUIDialogBusyNoCancel
  {
  public:
    void SetLastVisible(bool visible) { m_bLastVisible = visible; }
    void SetPreviouslyRunning(bool running) { m_wasRunning = running; }
    void SetActiveForTest(bool active) { m_active = active; }
    void SetClosingForTest(bool closing) { SetWindowClosing(closing); }
  };
  CTestBusyDialog dialog;
  EXPECT_FALSE(dialog.NeedsDialogProcessing());
  dialog.SetLastVisible(true);
  EXPECT_TRUE(dialog.NeedsDialogProcessing());
  dialog.SetLastVisible(false);
  dialog.SetPreviouslyRunning(true);
  EXPECT_TRUE(dialog.NeedsDialogProcessing());
  dialog.SetPreviouslyRunning(false);
  dialog.SetActiveForTest(true);
  EXPECT_TRUE(dialog.NeedsDialogProcessing());
  dialog.SetActiveForTest(false);
  dialog.SetClosingForTest(true);
  EXPECT_TRUE(dialog.NeedsDialogProcessing());
  dialog.SetClosingForTest(false);
  EXPECT_FALSE(dialog.NeedsDialogProcessing());
}

TEST(TestGUIWindowTransition, DormantSettingsDialogRetainsVisibilityAndCleanup)
{
  class CTestSettingsDialog final : public CGUIDialogSettingsBase
  {
  public:
    CTestSettingsDialog() : CGUIDialogSettingsBase(5493, "") {}
    void SetActiveForTest(bool value) { m_active = value; }
    void SetPreviouslyRunning(bool value) { m_wasRunning = value; }
    void SetClosingForTest(bool value) { SetWindowClosing(value); }
  protected:
    std::shared_ptr<CSettingSection> GetSection() override { return {}; }
    std::shared_ptr<CSetting> GetSetting(const std::string&) override { return {}; }
  };
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CTestSettingsDialog dialog;
  EXPECT_FALSE(dialog.NeedsDialogProcessing());
  dialog.SetActiveForTest(true);
  EXPECT_TRUE(dialog.NeedsDialogProcessing());
  dialog.SetActiveForTest(false);
  dialog.SetPreviouslyRunning(true);
  EXPECT_TRUE(dialog.NeedsDialogProcessing());
  dialog.SetPreviouslyRunning(false);
  dialog.SetClosingForTest(true);
  EXPECT_TRUE(dialog.NeedsDialogProcessing());
  dialog.SetClosingForTest(false);
  dialog.SetAutoClose(100);
  EXPECT_TRUE(dialog.NeedsDialogProcessing());
  dialog.CancelAutoClose();
  EXPECT_FALSE(dialog.NeedsDialogProcessing());
}

TEST(TestGUIProcessingObservation, QualifiedPlayerExpressionAndWakeGeneration)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CScopedImageWakePort port;
  CScopedGuiJobManagerRegistration jobs;
  CGUIInfoManager info;
  auto& player = info.GetInfoProviders().GetPlayerInfoProvider();
  auto expression = info.Register("Player.ShowInfo+Player.ShowTime", WINDOW_ID);
  ASSERT_TRUE(expression);
  auto& work = port.current->WorkAvailable();
  const auto before = work.SnapshotGuiWork();
  player.SetShowInfo(true);
  EXPECT_GT(work.SnapshotGuiWork(), before);
  const auto afterInfo = work.SnapshotGuiWork();
  player.SetShowInfo(true);
  EXPECT_EQ(work.SnapshotGuiWork(), afterInfo);
  player.SetShowTime(true);
  EXPECT_GT(work.SnapshotGuiWork(), afterInfo);
  info.ResetCache();
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(expression->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(expression->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  const auto afterTime = work.SnapshotGuiWork();
  player.SetShowTime(false);
  EXPECT_GT(work.SnapshotGuiWork(), afterTime);
  info.ResetCache();
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(expression->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  CDataCacheCore cache;
  const auto beforeSeek = work.SnapshotGuiWork();
  cache.SeekFinished(42);
  EXPECT_GT(work.SnapshotGuiWork(), beforeSeek);
  const auto afterSeek = work.SnapshotGuiWork();
  cache.Reset();
  EXPECT_GT(work.SnapshotGuiWork(), afterSeek);
}

TEST(TestGUIProcessingObservation, NumericWindowActivityRetainsOpaqueDialogFallback)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup()
    {
      manager.RemoveDialog(WINDOW_DIALOG_SEEK_BAR);
      if (manager.GetWindow(WINDOW_DIALOG_SEEK_BAR))
        manager.Remove(WINDOW_DIALOG_SEEK_BAR);
      for (const int id : {WINDOW_HOME, WINDOW_FULLSCREEN_VIDEO})
      {
        if (manager.GetWindow(id))
          manager.Remove(id);
      }
    }
  } cleanup{manager};
  class COpaqueDialog : public CGUIDialog
  {
  public:
    COpaqueDialog() : CGUIDialog(WINDOW_DIALOG_SEEK_BAR, "", DialogModalityType::MODELESS) {}
  };
  auto* dialog = new COpaqueDialog;
  ASSERT_TRUE(manager.Add(dialog));
  auto expression = info.Register("Window.IsActive(SeekBar)", WINDOW_ID);
  ASSERT_TRUE(expression);
  auto visibility = info.Register("Window.IsVisible(SeekBar)", WINDOW_ID);
  ASSERT_TRUE(visibility);
  auto namedVisibility = info.Register("Window.IsVisible(test-visibility.xml)", WINDOW_ID);
  ASSERT_TRUE(namedVisibility);
  auto namedActivity = info.Register("Window.IsActive(test-visibility.xml)", WINDOW_ID);
  ASSERT_TRUE(namedActivity);
  const auto checkNamedActivity = [&](bool expected, bool complete)
  {
    info.ResetCache();
    for (int pass = 0; pass < 2; ++pass)
    {
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_EQ(namedActivity->Get(WINDOW_ID), expected);
      EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
    }
  };
  dialog->SetProperty("xmlfile", "test-visibility.xml");
  checkNamedActivity(false, true);
  const auto checkVisibility = [&](bool expected)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(visibility->Get(WINDOW_ID), expected);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  };
  const auto check = [&](bool expected, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(false, true);
  checkVisibility(false);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(expression->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  const auto beforeRegister = work.SnapshotGuiWork();
  manager.RegisterDialog(dialog);
  EXPECT_GT(work.SnapshotGuiWork(), beforeRegister);
  check(true, false);
  checkVisibility(true);
  const auto checkNamed = [&](bool expected)
  {
    info.ResetCache();
    for (int pass = 0; pass < 2; ++pass)
    {
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_EQ(namedVisibility->Get(WINDOW_ID), expected);
      EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
    }
  };
  checkNamed(true);
  checkNamedActivity(true, false);
  const auto beforeRename = work.SnapshotGuiWork();
  dialog->SetProperty("xmlfile", "test-other.xml");
  EXPECT_GT(work.SnapshotGuiWork(), beforeRename);
  checkNamed(false);
  checkNamedActivity(false, true);
  dialog->SetProperty("xmlfile", "test-visibility.xml");
  checkNamed(true);
  checkNamedActivity(true, false);
  const auto afterRegister = work.SnapshotGuiWork();
  manager.RegisterDialog(dialog);
  EXPECT_EQ(work.SnapshotGuiWork(), afterRegister);
  manager.RemoveDialog(WINDOW_DIALOG_SEEK_BAR);
  EXPECT_GT(work.SnapshotGuiWork(), afterRegister);
  check(false, true);
  checkVisibility(false);
  checkNamed(false);
  checkNamedActivity(false, true);
  manager.Remove(WINDOW_DIALOG_SEEK_BAR);
  auto* ordinary = new CGUIDialog(WINDOW_DIALOG_SEEK_BAR, "", DialogModalityType::MODELESS);
  ASSERT_TRUE(manager.Add(ordinary));
  ordinary->SetProperty("xmlfile", "test-visibility.xml");
  manager.RegisterDialog(ordinary);
  check(true, true);
  checkVisibility(true);
  checkNamedActivity(true, true);
  manager.RemoveDialog(WINDOW_DIALOG_SEEK_BAR);
  check(false, true);
  checkVisibility(false);
  checkNamedActivity(false, true);
  // Exercise the real history producer through ordinary window navigation,
  // not the window manager's private history helpers.
  ASSERT_TRUE(manager.Add(new CTestAnimatedWindow(WINDOW_HOME)));
  ASSERT_TRUE(manager.Add(new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO)));
  manager.ActivateWindow(WINDOW_HOME);
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_HOME);
  EXPECT_FALSE(manager.ObserveWindowVisible(WINDOW_FULLSCREEN_VIDEO));
  manager.GetWindow(WINDOW_FULLSCREEN_VIDEO)->SetProperty("xmlfile", "test-visibility.xml");
  checkNamedActivity(false, true);
  expression = info.Register("Window.IsActive(FullscreenVideo)", WINDOW_ID);
  ASSERT_TRUE(expression);
  check(false, true);
  const auto beforeHistory = work.SnapshotGuiWork();
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  manager.AfterRender();
  manager.FrameMove();
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_FULLSCREEN_VIDEO);
  EXPECT_TRUE(manager.ObserveWindowVisible(WINDOW_FULLSCREEN_VIDEO));
  EXPECT_GT(work.SnapshotGuiWork(), beforeHistory);
  check(true, true);
  manager.GetWindow(WINDOW_FULLSCREEN_VIDEO)->SetProperty("xmlfile", "test-visibility.xml");
  checkNamedActivity(true, true);
  const auto afterHistory = work.SnapshotGuiWork();
  manager.PreviousWindow();
  manager.AfterRender();
  manager.FrameMove();
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_HOME);
  EXPECT_FALSE(manager.ObserveWindowVisible(WINDOW_FULLSCREEN_VIDEO));
  EXPECT_GT(work.SnapshotGuiWork(), afterHistory);
  check(false, true);
  checkNamedActivity(false, true);
}

TEST(TestGUIProcessingObservation, DialogCloseActivityPublishesEffectiveTransitions)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  class CActivityDialog : public CGUIDialog
  {
  public:
    CActivityDialog() : CGUIDialog(5495, "") { m_active = true; }
    bool HasAnimation(ANIMATION_TYPE type) override { return type == ANIM_TYPE_WINDOW_CLOSE; }
    void QueueAnimation(ANIMATION_TYPE) override {}
    using CGUIWindow::SetWindowClosing;
    using CGUIWindow::SetWindowAnimationsEnabled;
  } dialog;
  auto& work = port.current->WorkAvailable();
  const auto initial = work.SnapshotGuiWork();
  dialog.Close(false, 0, false);
  EXPECT_TRUE(dialog.IsAnimating(ANIM_TYPE_WINDOW_CLOSE));
  const auto closing = work.SnapshotGuiWork();
  EXPECT_GT(closing, initial);
  dialog.Close(false, 0, false);
  EXPECT_EQ(work.SnapshotGuiWork(), closing);
  dialog.DisableAnimations();
  EXPECT_FALSE(dialog.IsAnimating(ANIM_TYPE_WINDOW_CLOSE));
  const auto disabled = work.SnapshotGuiWork();
  EXPECT_GT(disabled, closing);
  dialog.DisableAnimations();
  EXPECT_EQ(work.SnapshotGuiWork(), disabled);
  dialog.SetWindowAnimationsEnabled(true);
  EXPECT_TRUE(dialog.IsAnimating(ANIM_TYPE_WINDOW_CLOSE));
  const auto enabled = work.SnapshotGuiWork();
  EXPECT_GT(enabled, disabled);
  dialog.SetWindowClosing(false);
  EXPECT_FALSE(dialog.IsAnimating(ANIM_TYPE_WINDOW_CLOSE));
  const auto reopened = work.SnapshotGuiWork();
  EXPECT_GT(reopened, enabled);
  dialog.SetWindowClosing(false);
  dialog.DisableAnimations();
  EXPECT_EQ(work.SnapshotGuiWork(), reopened);
}

TEST(TestGUIProcessingObservation, ActiveModalDependencyUsesPublishedLifecycleAuthority)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  class CModalDialog : public CGUIDialog
  {
  public:
    CModalDialog() : CGUIDialog(5496, "") {}
    using CGUIDialog::SetDialogModality;
    using CGUIWindow::SetWindowClosing;
    using CGUIWindow::SetWindowAnimationsEnabled;
  };
  class COpaqueDialog : public CGUIWindow
  {
  public:
    COpaqueDialog() : CGUIWindow(5497, "") {}
    bool IsDialog() const override { return true; }
  };
  auto expression = info.Register("System.HasActiveModalDialog", WINDOW_ID);
  ASSERT_TRUE(expression);
  const auto check = [&](bool expected, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(false, true);
  auto* dialog = new CModalDialog;
  ASSERT_TRUE(manager.Add(dialog));
  auto generation = work.SnapshotGuiWork();
  manager.RegisterDialog(dialog);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true, true);
  generation = work.SnapshotGuiWork();
  dialog->SetWindowClosing(true);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false, true);
  generation = work.SnapshotGuiWork();
  dialog->SetWindowClosing(true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  dialog->SetWindowAnimationsEnabled(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true, true);
  generation = work.SnapshotGuiWork();
  dialog->SetDialogModality(DialogModalityType::MODELESS);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false, true);
  generation = work.SnapshotGuiWork();
  dialog->SetDialogModality(DialogModalityType::MODAL);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true, true);
  generation = work.SnapshotGuiWork();
  manager.RemoveDialog(5496);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  manager.Remove(5496);
  check(false, true);

  auto* opaque = new COpaqueDialog;
  ASSERT_TRUE(manager.Add(opaque));
  manager.RegisterDialog(opaque);
  EXPECT_FALSE(manager.ObserveActiveModalDialog().has_value());
  check(false, false);
  manager.RemoveDialog(5497);
  manager.Remove(5497);
  check(false, true);

  class ForeignProvider : public KODI::GUILIB::GUIINFO::CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int,
                  const KODI::GUILIB::GUIINFO::CGUIInfo&, std::string*) const override
    { return false; }
    bool GetInt(int&, const CGUIListItem*, int,
                const KODI::GUILIB::GUIINFO::CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int,
                 const KODI::GUILIB::GUIINFO::CGUIInfo&) const override { return false; }
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  check(false, false);
  providers.UnregisterProvider(&foreign);
  check(false, true);
}

TEST(TestGUIProcessingObservation, ExplicitWindowPropertyComparisonTracksProducerChanges)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup()
    {
      if (manager.GetWindow(WINDOW_DIALOG_PLAYER_PROCESS_INFO))
        manager.Remove(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
    }
  } cleanup{manager};
  auto expression = info.Register(
      "String.IsEqual(Window(PlayerProcessInfo).Property(PlayerInfoDialogFocus),5566)", WINDOW_ID);
  ASSERT_TRUE(expression);
  auto contextual = info.Register("String.IsEqual(Window.Property(PlayerInfoDialogFocus),5566)",
                                  WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  ASSERT_TRUE(contextual);
  const auto checkContext = [&](bool expected)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(contextual->Get(WINDOW_DIALOG_PLAYER_PROCESS_INFO), expected);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  };
  const auto check = [&](bool expected, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(false, false); // The absent provider answer cannot certify the value.
  auto* window = new CGUIWindow(WINDOW_DIALOG_PLAYER_PROCESS_INFO, "");
  const auto beforeAdd = work.SnapshotGuiWork();
  ASSERT_TRUE(manager.Add(window));
  EXPECT_GT(work.SnapshotGuiWork(), beforeAdd);
  check(false, true);
  checkContext(false);
  const auto beforeSet = work.SnapshotGuiWork();
  window->SetProperty("PlayerInfoDialogFocus", "5566");
  EXPECT_GT(work.SnapshotGuiWork(), beforeSet);
  check(true, true);
  checkContext(true);
  const auto afterSet = work.SnapshotGuiWork();
  window->SetProperty("playerinfodialogfocus", "5566");
  EXPECT_EQ(work.SnapshotGuiWork(), afterSet);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(expression->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  window->ClearProperties();
  EXPECT_GT(work.SnapshotGuiWork(), afterSet);
  check(false, true);
  checkContext(false);
  const auto afterClear = work.SnapshotGuiWork();
  window->ClearProperties();
  EXPECT_EQ(work.SnapshotGuiWork(), afterClear);
  manager.Remove(WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  EXPECT_GT(work.SnapshotGuiWork(), afterClear);
  check(false, false);
}

TEST(TestGUIProcessingObservation, PlayerStateNotificationsTrackActualTransitions)
{
  CScopedImageWakePort port;
  CDataCacheCore cache;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  cache.SetSpeed(1.0f, 1.0f);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetSpeed(1.0f, 2.0f);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetSpeed(1.1f, 2.0f);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetStateSeeking(true);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetStateSeeking(true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetStateSeeking(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.Reset();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.Reset();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  CApplicationPlayer emptyPlayer;
  bool qualified = false;
  EXPECT_FALSE(emptyPlayer.IsPausedPlayback(&qualified));
  EXPECT_TRUE(qualified);
  qualified = false;
  EXPECT_FALSE(emptyPlayer.IsCaching(&qualified));
  EXPECT_TRUE(qualified);
  qualified = false;
  EXPECT_EQ(emptyPlayer.GetCacheLevel(&qualified), 0);
  EXPECT_TRUE(qualified);
}

TEST(TestGUIProcessingObservation, AbsentPlayerHasNoGuiPassObligation)
{
  CApplicationPlayer player;
  ASSERT_FALSE(player.HasPlayer());
  bool subtitleWork = true;
  EXPECT_TRUE(player.CanSkipPlayerGuiPassForRetainedVideo(&subtitleWork));
  EXPECT_FALSE(subtitleWork);
}

TEST(TestGUIProcessingObservation, PlaybackRateAndSeekLabelsPublishEffectiveChanges)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CScopedImageWakePort port;
  CDataCacheCore cache;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  cache.SetSpeed(1.1f, 1.0f);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetSpeed(1.1f, 1.0f);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.Reset();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.Reset();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  CSeekHandler seek;
  seek.ClearSeekStepValue();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  seek.SeekSeconds(1, 10);
  EXPECT_EQ(seek.GetSeekStepValue(), 10);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  seek.ClearSeekStepValue();
  EXPECT_EQ(seek.GetSeekStepValue(), 0);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  seek.ClearSeekStepValue();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  CGUIInfoManager info;
  auto expression = info.Register("!Player.Playing+!Player.IsTempo+!Player.Forwarding2x+"
                                  "!Player.Rewinding2x", WINDOW_ID);
  ASSERT_TRUE(expression);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(expression->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  for (int id : {PLAYER_SEEKOFFSET, PLAYER_SEEKSTEPSIZE, PLAYER_SEEKSTEPVALUE, PLAYER_PLAYSPEED})
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    (void)info.GetLabel(id, WINDOW_ID);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete) << id;
  }
}

TEST(TestGUIProcessingObservation, SeekLabelExpressionsRetainProviderAndDeadlineAuthority)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CGUIInfoManager info;
  for (const auto* label : {"Player.SeekOffset", "Player.SeekOffset(hh:mm:ss)",
                           "Player.SeekStepSize", "Player.SeekStepValue"})
  {
    const std::string text = std::string{"String.IsEmpty("} + label + ")";
    auto empty = info.Register(text, WINDOW_ID);
    auto notEmpty = info.Register("!" + text, WINDOW_ID);
    ASSERT_TRUE(empty);
    ASSERT_TRUE(notEmpty);
    const bool expected = info.GetImage(info.TranslateString(label), WINDOW_ID).empty();
    for (int pass = 0; pass < 2; ++pass)
    {
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_EQ(empty->Get(WINDOW_ID), expected) << label;
      EXPECT_EQ(notEmpty->Get(WINDOW_ID), !expected) << label;
      EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete) << label;
    }
  }

  // An independently timed operand must still contribute its deadline when needed.
  auto& cache = CServiceBroker::GetDataCacheCore();
  struct ResetCacheOnExit
  {
    CDataCacheCore& cache;
    ~ResetCacheOnExit() { cache.Reset(); }
  } cleanup{cache};
  cache.SeekFinished(1000);
  info.ResetCache();
  auto recent = info.Register("!String.IsEmpty(Player.SeekOffset)+Player.HasPerformedSeek(3)",
                              WINDOW_ID);
  ASSERT_TRUE(recent);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(recent->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
    EXPECT_EQ(scope.GetObservation().earliestDeadline, cache.RecentSeekDeadline(3));
    EXPECT_TRUE(scope.GetObservation().earliestDeadline);
  }
  cache.Reset();
  info.ResetCache();
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(recent->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
    EXPECT_FALSE(scope.GetObservation().earliestDeadline);
  }
}

TEST(TestGUIProcessingObservation, CurrentItemMetadataPublishesPositiveAndNegativeAnswers)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CScopedImageWakePort port;
  CGUIInfoManager info;
  auto episode = info.Register("VideoPlayer.Content(episodes)", WINDOW_ID);
  auto live = info.Register("VideoPlayer.Content(livetv)", WINDOW_ID);
  auto epg = info.Register("VideoPlayer.HasEPG", WINDOW_ID);
  auto art = info.Register("String.IsEmpty(Player.Art(clearlogo))", WINDOW_ID);
  auto artNegated = info.Register("!String.IsEmpty(Player.Art(clearlogo))", WINDOW_ID);
  ASSERT_TRUE(episode && live && epg && art && artNegated);
  const auto check = [&](bool hasEpisode, bool hasArt)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(episode->Get(WINDOW_ID), hasEpisode);
    EXPECT_FALSE(live->Get(WINDOW_ID));
    EXPECT_FALSE(epg->Get(WINDOW_ID));
    EXPECT_EQ(art->Get(WINDOW_ID), !hasArt);
    EXPECT_EQ(artNegated->Get(WINDOW_ID), hasArt);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  };
  check(false, false);
  check(false, false);
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  CFileItem item;
  item.SetMimeType("video/x-matroska");
  item.GetVideoInfoTag()->m_type = MediaTypeEpisode;
  item.SetArt("clearlogo", "episode-logo.png");
  info.UpdateCurrentItem(item);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  check(true, true); // Publication invalidates the previously cached negative answers.
  check(true, true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation); // Reads do not manufacture producer work.
  item.GetVideoInfoTag()->m_type = MediaTypeMovie;
  item.SetArt("clearlogo", "");
  info.UpdateCurrentItem(item);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false, false);
  generation = work.SnapshotGuiWork();
  info.ResetCurrentItem();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false, false);

  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int, const CGUIInfo&,
                  std::string*) const override { return false; }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  info.ResetCache();
  for (const auto& expression : {episode, live, epg, art})
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    (void)expression->Get(WINDOW_ID);
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  }
  providers.UnregisterProvider(&foreign);
  info.ResetCache();
  check(false, false);
}

TEST(TestGUIProcessingObservation, CapabilityAndChapterCountUseImmediateStatePublication)
{
  using Change = SPlayerState::GuiCacheChange;
  const SPlayerState initial;
  auto state = initial;
  state.canseek = true;
  EXPECT_EQ(initial.ClassifyGuiCacheChange(state), Change::IMMEDIATE);
  EXPECT_EQ(state.ClassifyGuiCacheChange(initial), Change::IMMEDIATE);
  state = initial;
  state.canpause = true;
  EXPECT_EQ(initial.ClassifyGuiCacheChange(state), Change::IMMEDIATE);
  state = initial;
  state.cantempo = true;
  EXPECT_EQ(initial.ClassifyGuiCacheChange(state), Change::IMMEDIATE);
  state = initial;
  state.cache_level = 0.5;
  state.chapters.emplace_back("Chapter", std::chrono::milliseconds{0});
  EXPECT_EQ(initial.ClassifyGuiCacheChange(state), Change::IMMEDIATE);
  EXPECT_EQ(state.ClassifyGuiCacheChange(initial), Change::IMMEDIATE);
  auto sameCount = state;
  sameCount.chapters.front().first = "New name";
  EXPECT_EQ(state.ClassifyGuiCacheChange(sameCount), Change::IMMEDIATE);
  sameCount = state;
  sameCount.chapter = 1;
  EXPECT_EQ(state.ClassifyGuiCacheChange(sameCount), Change::IMMEDIATE);
  sameCount = state;
  sameCount.chapters.front().second = std::chrono::milliseconds{1000};
  EXPECT_EQ(state.ClassifyGuiCacheChange(sameCount), Change::IMMEDIATE);
  EXPECT_EQ(state.ClassifyGuiCacheChange(state), Change::NONE);

  CApplicationPlayer emptyPlayer;
  bool qualified = false;
  EXPECT_FALSE(emptyPlayer.CanSeek(&qualified));
  EXPECT_TRUE(qualified);
  qualified = false;
  EXPECT_FALSE(emptyPlayer.CanPause(&qualified));
  EXPECT_TRUE(qualified);
  qualified = false;
  EXPECT_FALSE(emptyPlayer.SupportsTempo(&qualified));
  EXPECT_TRUE(qualified);
  qualified = false;
  EXPECT_EQ(emptyPlayer.GetChapterCount(&qualified), 0);
  EXPECT_TRUE(qualified);
  qualified = false;
  EXPECT_FALSE(emptyPlayer.IsPlayingGame(&qualified));
  EXPECT_TRUE(qualified);
  qualified = false;
  EXPECT_FALSE(emptyPlayer.IsLiveStream(&qualified));
  EXPECT_TRUE(qualified);
}

TEST(TestGUIProcessingObservation, RealtimeStatePublishesOnlyEffectiveChanges)
{
  CScopedImageWakePort port;
  class TestProcessInfo : public CProcessInfo
  {
  public:
    TestProcessInfo() = default;
  };
  TestProcessInfo process;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  EXPECT_FALSE(process.IsRealtimeStream());
  process.SetStateRealtime(false);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  process.SetStateRealtime(true);
  EXPECT_TRUE(process.IsRealtimeStream());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  process.SetStateRealtime(true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  process.SetStateRealtime(false);
  EXPECT_FALSE(process.IsRealtimeStream());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, AlarmPresencePublishesMembershipAndQualifiesKnownProvider)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CScopedImageWakePort port;
  // A private alarm worker avoids modifying the application's shutdown timer.
  class CTestAlarmClock : public CAlarmClock
  {
  public:
    ~CTestAlarmClock() override { StopThread(); }
  } alarm;
  auto& work = port.current->WorkAvailable();
  constexpr auto name = "qualification-presence-test";
  EXPECT_FALSE(alarm.HasAlarm(name));
  auto generation = work.SnapshotGuiWork();
  alarm.Stop(name, true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  alarm.Start(name, 3600.f, "", true);
  EXPECT_TRUE(alarm.HasAlarm(name));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  alarm.Stop(name, true);
  EXPECT_FALSE(alarm.HasAlarm(name));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  alarm.Stop(name, true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  CGUIInfoManager info;
  auto& alarmPositionObserver = info.GetInfoProviders().GetSystemInfoProvider();
  const CGUIInfo alarmPosition(SYSTEM_ALARM_POS);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(alarmPositionObserver.ObserveAlarmPosition(alarmPosition, alarm));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  ASSERT_FALSE(g_alarmClock.HasAlarm("shutdowntimer"));
  {
    std::string value;
    CFileItem providerItem("alarm-position-provider-route");
    GUIProcessingObservationScope scope(std::nullopt, true);
    ASSERT_TRUE(info.GetInfoProviders().GetLabel(value, &providerItem, WINDOW_ID, alarmPosition,
                                                nullptr));
    EXPECT_TRUE(value.empty());
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  alarm.Start("shutdowntimer", 3600.f, "", true);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(alarmPositionObserver.ObserveAlarmPosition(alarmPosition, alarm));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  alarm.Stop("shutdowntimer", true);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(alarmPositionObserver.ObserveAlarmPosition(alarmPosition, alarm));
  }

  auto expression = info.Register("!System.HasAlarm(qualification-presence-test)", WINDOW_ID);
  ASSERT_TRUE(expression);
  const auto check = [&](bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(expression->Get(WINDOW_ID));
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(true);
  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int, const CGUIInfo&, std::string*) const override
    { return false; }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  check(false);
  providers.UnregisterProvider(&foreign);
  check(true);
}

TEST(TestGUIProcessingObservation, MediaPresenceUsesPublishedPlayerLifecycleAuthority)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CGUIInfoManager info;
  CApplicationPlayer emptyPlayer;
  bool qualified = false;
  EXPECT_FALSE(emptyPlayer.IsPlaying(&qualified));
  EXPECT_TRUE(qualified);
  const auto positive = info.Register("Player.HasMedia", WINDOW_ID);
  const auto negative = info.Register("!Player.HasMedia", WINDOW_ID);
  ASSERT_TRUE(positive);
  ASSERT_TRUE(negative);
  const auto check = [&](bool complete)
  {
    info.ResetCache();
    for (int pass = 0; pass < 2; ++pass)
    {
      {
        GUIProcessingObservationScope scope(std::nullopt, true);
        EXPECT_FALSE(positive->Get(WINDOW_ID));
        EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
      }
      {
        GUIProcessingObservationScope scope(std::nullopt, true);
        EXPECT_TRUE(negative->Get(WINDOW_ID));
        EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
      }
    }
  };
  check(true);
  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int, const CGUIInfo&, std::string*) const override
    { return false; }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  check(false);
  providers.UnregisterProvider(&foreign);
  check(true);
}

TEST(TestGUIProcessingObservation, CapabilityExpressionsRetainProducerAuthority)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CGUIInfoManager info;
  for (const auto* text : {"Player.SeekEnabled", "!Player.PauseEnabled", "Player.TempoEnabled",
                           "Player.HasGame", "Player.IsLive", "Player.HasVideo", "Player.HasAudio",
                           "MusicPlayer.Content(livetv)",
                           "Integer.IsGreater(Player.ChapterCount,0)",
                           "String.IsEmpty(Player.ChapterCount)", "Player.ChapterCount",
                           "Player.Chapter", "String.IsEmpty(Player.ChapterName)",
                           "Player.HasSceneMarkers", "Player.HasBookmarks"})
  {
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression) << text;
    for (int pass = 0; pass < 2; ++pass)
    {
      GUIProcessingObservationScope scope(std::nullopt, true);
      (void)expression->Get(WINDOW_ID);
      EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete) << text;
    }
  }
  for (int id : {PLAYER_CHAPTERCOUNT, PLAYER_CHAPTER})
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    int value = -1;
    EXPECT_TRUE(info.GetInt(value, id, WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  for (int id : {PLAYER_CHAPTER, PLAYER_CHAPTERNAME, PLAYER_EDITLIST, PLAYER_CUTS,
                 PLAYER_SCENE_MARKERS, PLAYER_CHAPTERS, PLAYER_BOOKMARKS})
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    (void)info.GetLabel(id, WINDOW_ID);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete) << id;
  }
}

TEST(TestGUIProcessingObservation, TimelineContentPublishesChangesAndBounds)
{
  CScopedImageWakePort port;
  CDataCacheCore cache;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  using namespace std::chrono_literals;
  cache.SetPlayTimes(0, 0, 0, 10000);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetBookmarks({1000ms});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  const auto snapshot = cache.GetBookmarks();
  cache.SetBookmarks({1000ms});
  cache.SetPlayTimes(0, 1000, 0, 10000);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetPlayTimes(0, 1000, 0, 20000);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetBookmarks({2000ms});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_EQ(snapshot, (std::vector<std::chrono::milliseconds>{1000ms}));
  generation = work.SnapshotGuiWork();
  PlaybackTimeSnapshot current{0, 1000, 0, 25000, 2, 1};
  ASSERT_TRUE(cache.SetPlayTimes(current));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  auto stale = current;
  stale.timelineGeneration = 1;
  stale.max = 30000;
  EXPECT_FALSE(cache.SetPlayTimes(stale));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  current.current = 2000;
  ASSERT_TRUE(cache.SetPlayTimes(current));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetCuts({1000ms});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetCuts({1000ms});
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetSceneMarkers({2000ms});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetSceneMarkers({2000ms});
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetChapters({{"Chapter", 2}});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetChapters({{"Chapter", 2}});
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetEditList({{1000ms, 2000ms, EDL::Action::CUT}});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.SetEditList({{1000ms, 2000ms, EDL::Action::CUT}});
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.SetEditList({{1000ms, 2000ms, EDL::Action::MUTE}});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.Reset();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(cache.GetBookmarks().empty());
  EXPECT_TRUE(cache.GetEditList().empty());
  generation = work.SnapshotGuiWork();
  cache.Reset();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, DurationPublishesVisibleTransitionsAndRejectsStaleBounds)
{
  CScopedImageWakePort port;
  CDataCacheCore cache;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  cache.SetPlayTimes(0, 0, 0, 1);
  EXPECT_GT(work.SnapshotGuiWork(), generation); // HasDuration becomes true
  generation = work.SnapshotGuiWork();
  cache.SetPlayTimes(0, 0, 0, 100);
  EXPECT_EQ(work.SnapshotGuiWork(), generation); // same displayed seconds
  cache.SetPlayTimes(0, 0, 0, 10000);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  PlaybackTimeSnapshot timing{0, 1000, 0, 10100, 2, 1};
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  timing.min = 2000;
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  auto stale = timing;
  stale.timelineGeneration = 1;
  stale.max = 40000;
  EXPECT_FALSE(cache.SetPlayTimes(stale));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  cache.Reset();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  cache.Reset();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, GpuAuthorityObservationWakesOnceOnEffectiveChange)
{
  using namespace KODI::UTILS;
  using namespace KODI::RENDERING;
  CScopedImageWakePort port;
  GpuTelemetryStore store;
  const GraphicsExecutionContextIdentity context{GraphicsBackendType::VULKAN,
                                                  GraphicsPhysicalDeviceIdentity{7}, 11};
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  EXPECT_FALSE(store.GetDeviceAuthority(true));
  const auto first = store.PublishDeviceAuthority(context, 101, 4);
  ASSERT_TRUE(first);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  const auto second = store.PublishDeviceAuthority(context, 101, 5);
  ASSERT_TRUE(second);
  EXPECT_EQ(work.SnapshotGuiWork(), generation); // observation consumed
  EXPECT_EQ(store.GetDeviceAuthority(true), second);
  EXPECT_EQ(store.PublishDeviceAuthority(context, 101, 5), second);
  EXPECT_FALSE(store.WithdrawDeviceAuthority(context, 101, 4));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(store.WithdrawDeviceAuthority(context, 101, 5));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  EXPECT_FALSE(store.WithdrawDeviceAuthority(context, 101, 5));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, DurationExpressionsRetainProducerAuthority)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CGUIInfoManager info;
  for (const auto* text : {"Player.HasDuration", "String.IsEmpty(Player.Duration)",
                           "!String.IsEmpty(Player.Duration)"})
  {
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression) << text;
    for (int pass = 0; pass < 2; ++pass)
    {
      GUIProcessingObservationScope scope(std::nullopt, true);
      (void)expression->Get(WINDOW_ID);
      EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete) << text;
    }
  }
}

TEST(TestGUIProcessingObservation, CachePublicationUsesVisibleIntegerAndBufferingState)
{
  SPlayerState oldState;
  oldState.cache_level = 0.421;
  SPlayerState candidate = oldState;
  candidate.cache_level = 0.429;
  EXPECT_EQ(oldState.CacheLevelForGui(), 42);
  EXPECT_FALSE(oldState.GuiCacheStateDiffers(candidate));
  candidate.cache_level = 0.431;
  EXPECT_TRUE(oldState.GuiCacheStateDiffers(candidate));
  candidate = oldState;
  candidate.caching = true;
  EXPECT_TRUE(oldState.GuiCacheStateDiffers(candidate));
  candidate.isInMenu = true;
  EXPECT_FALSE(oldState.GuiCacheStateDiffers(candidate));
  candidate.Clear();
  EXPECT_TRUE(oldState.GuiCacheStateDiffers(candidate));
}

TEST(TestGUIProcessingObservation, NumericSeekPublishesValueAndExactExpiry)
{
  class NumericSeekHandler : public CSeekHandler
  {
  public:
    using CSeekHandler::ChangeTimeCode;
  };
  CScopedImageWakePort port;
  NumericSeekHandler seek;
  std::optional<std::chrono::steady_clock::time_point> deadline;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  EXPECT_FALSE(seek.GetGuiTimeCodeSeconds(deadline));
  EXPECT_FALSE(deadline);
  const auto before = std::chrono::steady_clock::now();
  seek.ChangeTimeCode(ACTION_JUMP_SMS2);
  const auto after = std::chrono::steady_clock::now();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  ASSERT_EQ(seek.GetGuiTimeCodeSeconds(deadline), 2);
  ASSERT_TRUE(deadline);
  EXPECT_GE(*deadline, before + std::chrono::milliseconds(2500));
  EXPECT_LE(*deadline, after + std::chrono::milliseconds(2500));
  generation = work.SnapshotGuiWork();
  const auto firstDeadline = *deadline;
  seek.ChangeTimeCode(ACTION_JUMP_SMS2);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  ASSERT_EQ(seek.GetGuiTimeCodeSeconds(deadline), 22);
  ASSERT_TRUE(deadline);
  EXPECT_GE(*deadline, firstDeadline);
  generation = work.SnapshotGuiWork();
  seek.ResetAndClearSeekStepValue();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(seek.GetGuiTimeCodeSeconds(deadline));
  EXPECT_FALSE(deadline);
  generation = work.SnapshotGuiWork();
  seek.ResetAndClearSeekStepValue();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, AbsentPvrInputAndEmptyPlayerExpressionsAreQualified)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CGUIInfoManager info;
  auto expression = info.Register("String.IsEmpty(PVR.ChannelNumberInput)+"
                                  "String.IsEmpty(Player.SeekNumeric)+"
                                  "!Player.Caching+!Player.Paused+"
                                  "!Player.Forwarding+!Player.Rewinding+"
                                  "!Integer.IsGreater(Player.CacheLevel,0)", WINDOW_ID);
  ASSERT_TRUE(expression);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(expression->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(expression->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  using namespace KODI::GUILIB::GUIINFO;
  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string& value, const CFileItem*, int, const CGUIInfo& info,
                  std::string*) const override
    {
      if (info.GetInfo() != PVR_CHANNEL_NUMBER_INPUT)
        return false;
      value = "123";
      return true;
    }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  info.ResetCache();
  {
    auto pvr = info.Register("String.IsEmpty(PVR.ChannelNumberInput)", WINDOW_ID);
    EXPECT_TRUE(pvr);
    if (pvr)
    {
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_FALSE(pvr->Get(WINDOW_ID));
      EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
    }
  }
  providers.UnregisterProvider(&foreign);
}

TEST(TestGUIProcessingObservation, RecordedBlockersQualifyInNativeFullscreenTraversal)
{
  using namespace KODI::GUILIB::GUIINFO;
  class CNativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
    const std::string GetName() override { return "wayland-vulkan"; }
  };
  class CTestFullscreenWindow : public CGUIWindowFullScreen
  {
  public:
    CTestFullscreenWindow()
    {
      SetProperty("xmlfile", "");
      m_loadType = KEEP_IN_MEMORY;
      m_windowLoaded = true;
    }
    bool OnMessage(CGUIMessage& message) override
    {
      // The real fullscreen window redirects to the previous window when no
      // player is active. This fixture needs its native fullscreen traversal
      // contract without constructing a playback session.
      if (message.GetMessage() == GUI_MSG_WINDOW_INIT)
        return CGUIWindow::OnMessage(message);
      return CGUIWindowFullScreen::OnMessage(message);
    }
    void Process(unsigned int currentTime, CDirtyRegionList& dirtyRegions) override
    {
      CGUIWindow::Process(currentTime, dirtyRegions);
    }
  };
  class CDependencyControl : public CGUIControl
  {
  public:
    explicit CDependencyControl(std::function<void()> evaluate)
      : CGUIControl(WINDOW_FULLSCREEN_VIDEO, CHILD_ID, 0.0f, 0.0f, 10.0f, 10.0f),
        m_evaluate(std::move(evaluate))
    {
    }
    CDependencyControl* Clone() const override { return new CDependencyControl(*this); }
    void Process(unsigned int currentTime, CDirtyRegionList& dirtyRegions) override
    {
      m_evaluate();
      CGUIControl::Process(currentTime, dirtyRegions);
    }

  private:
    std::function<void()> m_evaluate;
  };
  struct CScopedAnnouncementManager
  {
    CScopedAnnouncementManager()
      : previous(CServiceBroker::GetAnnouncementManager()),
        current(std::make_shared<ANNOUNCEMENT::CAnnouncementManager>())
    {
      CServiceBroker::RegisterAnnouncementManager(current);
    }
    ~CScopedAnnouncementManager()
    {
      if (previous)
        CServiceBroker::RegisterAnnouncementManager(previous);
      else
        CServiceBroker::UnregisterAnnouncementManager();
    }
    std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> previous;
    std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> current;
  } announcementManager;
  class CTestServiceManager : public CServiceManager
  {
  public:
    void InstallPeripherals(CInputManager& inputManager,
                            KODI::GAME::CControllerManager& controllerManager)
    {
      m_peripherals = std::make_unique<PERIPHERALS::CPeripherals>(inputManager, controllerManager);
    }
  };
  struct CScopedMuteServices
  {
    CScopedMuteServices(CInputManager& inputManager,
                        KODI::GAME::CControllerManager& controllerManager)
      : previous(std::move(g_application.m_ServiceManager))
    {
      auto services = std::make_unique<CTestServiceManager>();
      services->InstallPeripherals(inputManager, controllerManager);
      g_application.m_ServiceManager = std::move(services);
    }
    ~CScopedMuteServices()
    {
      g_application.m_ServiceManager.reset();
      g_application.m_ServiceManager = std::move(previous);
    }
    std::unique_ptr<CServiceManager> previous;
  };

  CNativeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  ADDON::CAddonMgr addonManager;
  CInputManager inputManager;
  KODI::GAME::CControllerManager controllerManager(addonManager);
  CScopedMuteServices muteServices(inputManager, controllerManager);
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& advancedSettings = *CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  struct CRestoreSmartRedraw
  {
    explicit CRestoreSmartRedraw(bool& value) : target(value), original(value) {}
    ~CRestoreSmartRedraw() { target = original; }
    bool& target;
    bool original;
  } restoreSmartRedraw(advancedSettings.m_guiSmartRedraw);
  advancedSettings.m_guiSmartRedraw = false;

  const auto muted = info.Register("player.muted", WINDOW_FULLSCREEN_VIDEO);
  const auto screenEmpty =
      info.Register("string.isempty(system.screenresolution)", WINDOW_FULLSCREEN_VIDEO);
  const auto screenNotEmpty =
      info.Register("!string.isempty(system.screenresolution)", WINDOW_FULLSCREEN_VIDEO);
  ASSERT_TRUE(muted);
  ASSERT_TRUE(screenEmpty);
  ASSERT_TRUE(screenNotEmpty);

  std::array<bool, 3> booleanResults{};
  std::array<int, 2> integerResults{};
  std::array<bool, 2> integerAnswered{};
  unsigned int queryPasses = 0;
  auto* fullscreen = new CTestFullscreenWindow;
  ASSERT_TRUE(manager.Add(fullscreen));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_FULLSCREEN_VIDEO);
  auto* dependencyControl = new CDependencyControl(
      [&]
      {
        const auto evaluateCached = [](const auto& expression)
        {
          const bool first = expression->Get(WINDOW_FULLSCREEN_VIDEO);
          const bool cached = expression->Get(WINDOW_FULLSCREEN_VIDEO);
          EXPECT_EQ(cached, first);
          return cached;
        };
        booleanResults[0] = evaluateCached(muted);
        booleanResults[1] = evaluateCached(screenEmpty);
        booleanResults[2] = evaluateCached(screenNotEmpty);
        integerAnswered[0] =
            info.GetInt(integerResults[0], PVR_EPG_EVENT_PROGRESS, WINDOW_FULLSCREEN_VIDEO);
        integerAnswered[1] =
            info.GetInt(integerResults[1], PVR_TIMESHIFT_SEEKBAR, WINDOW_FULLSCREEN_VIDEO);
        ++queryPasses;
      });
  dependencyControl->SetVisible(true);
  fullscreen->AddControl(dependencyControl);

  for (unsigned int pass = 0; pass < 2; ++pass)
  {
    const auto observation = manager.Process(pass + 1);
    EXPECT_TRUE(observation.informationDependenciesComplete);
    ASSERT_EQ(queryPasses, pass + 1);
    EXPECT_NE(booleanResults[1], booleanResults[2]);
    EXPECT_FALSE(integerAnswered[0]);
    EXPECT_FALSE(integerAnswered[1]);
    EXPECT_EQ(integerResults, (std::array<int, 2>{0, 0}));
  }
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
}

TEST(TestGUIProcessingObservation, AbsentPvrIntegersDoNotMaskActiveOrUnknownProviders)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CGUIInfoManager info;
  auto& providers = info.GetInfoProviders();
  const auto readPvrIntegers = [&](bool expectedComplete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    int epgProgress = -1;
    int timeshiftSeekbar = -1;
    EXPECT_FALSE(info.GetInt(epgProgress, PVR_EPG_EVENT_PROGRESS, WINDOW_ID));
    EXPECT_FALSE(info.GetInt(timeshiftSeekbar, PVR_TIMESHIFT_SEEKBAR, WINDOW_ID));
    EXPECT_EQ(epgProgress, 0);
    EXPECT_EQ(timeshiftSeekbar, 0);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, expectedComplete);
  };

  // No PVR provider is authoritative for ordinary media; both labels resolve to zero.
  readPvrIntegers(true);

  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int, const CGUIInfo&, std::string*) const override
    {
      return false;
    }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  providers.RegisterProvider(&foreign, false);
  readPvrIntegers(false);
  providers.UnregisterProvider(&foreign);

  PVR::CPVRGUIInfo activePvr;
  providers.RegisterProvider(&activePvr);
  CFileItem ordinaryMedia("ordinary-media.mkv");
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    int epgProgress = -1;
    ASSERT_TRUE(
        providers.GetInt(epgProgress, &ordinaryMedia, WINDOW_ID, CGUIInfo(PVR_EPG_EVENT_PROGRESS)));
    EXPECT_EQ(epgProgress, 0);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
    EXPECT_TRUE(scope.GetObservation().earliestDeadline);
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    int timeshiftSeekbar = -1;
    ASSERT_TRUE(providers.GetInt(timeshiftSeekbar, &ordinaryMedia, WINDOW_ID,
                                 CGUIInfo(PVR_TIMESHIFT_SEEKBAR)));
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  }
  providers.UnregisterProvider(&activePvr);
}

TEST(TestGUIProcessingObservation, DecisiveBooleanOperandOwnsInformationWitness)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CGUIInfoManager info;
  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string& value, const CFileItem*, int, const CGUIInfo& query,
                  std::string*) const override
    {
      if (query.GetInfo() != PVR_CHANNEL_NUMBER_INPUT)
        return false;
      ++calls;
      value = input;
      GUIProcessingObservationScope::ObserveDeadline(deadline);
      return true;
    }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    mutable unsigned int calls{0};
    std::string input;
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(10);
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  const auto check = [&](const char* text, bool expected, bool complete)
  {
    info.ResetCache();
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression);
    for (int pass = 0; pass < 2; ++pass)
    {
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_EQ(expression->Get(WINDOW_ID), expected);
      const auto observation = scope.GetObservation();
      EXPECT_EQ(observation.informationDependenciesComplete, complete);
      if (complete)
        EXPECT_FALSE(observation.earliestDeadline);
      else
        EXPECT_EQ(observation.earliestDeadline, foreign.deadline);
    }
  };
  foreign.input.clear(); // Unknown provider answers true, qualified false decides AND.
  check("String.IsEmpty(PVR.ChannelNumberInput)+false", false, true);
  EXPECT_GT(foreign.calls, 0u);
  check("String.IsEmpty(PVR.ChannelNumberInput)+true", true, false);
  foreign.input = "123"; // Unknown provider answers false, qualified true decides OR.
  check("String.IsEmpty(PVR.ChannelNumberInput)|true", true, true);
  check("String.IsEmpty(PVR.ChannelNumberInput)|false", false, false);
  check("[String.IsEmpty(PVR.ChannelNumberInput)|true]+true", true, true);
  // The very same unknown leaf is still conservative when read independently.
  check("String.IsEmpty(PVR.ChannelNumberInput)", false, false);
  providers.UnregisterProvider(&foreign);
}

TEST(TestGUIProcessingObservation, SettledDialogTimerRevokesVisibilityOnlyAdmission)
{
  CScopedImageWakePort port;
  class TestDialog : public CGUIDialog
  {
  public:
    TestDialog() : CGUIDialog(5494, "") {}
    void SetSettled()
    {
      m_active = true;
      m_wasRunning = true;
      m_hasProcessed = true;
    }
    void SetClosingForTest(bool value) { SetWindowClosing(value); }
    void SetPreviouslyRunning(bool value) { m_wasRunning = value; }
  } dialog;
  EXPECT_FALSE(dialog.HasSettledVisibilityProcessingState());
  dialog.SetSettled();
  EXPECT_TRUE(dialog.HasSettledVisibilityProcessingState());
  auto& wake = port.current->WorkAvailable();
  const auto before = wake.SnapshotGuiWork();
  dialog.SetAutoClose(100);
  EXPECT_FALSE(dialog.HasSettledVisibilityProcessingState());
  EXPECT_GT(wake.SnapshotGuiWork(), before);
  const auto armed = wake.SnapshotGuiWork();
  dialog.SetAutoClose(100);
  EXPECT_EQ(wake.SnapshotGuiWork(), armed);
  dialog.CancelAutoClose();
  EXPECT_TRUE(dialog.HasSettledVisibilityProcessingState());
  dialog.SetClosingForTest(true);
  EXPECT_FALSE(dialog.HasSettledVisibilityProcessingState());
  dialog.SetClosingForTest(false);
  dialog.SetPreviouslyRunning(false);
  EXPECT_FALSE(dialog.HasSettledVisibilityProcessingState());
}

TEST(TestGUIProcessingObservation, PowerVisibilityAndDebugThresholdPublishOnlyChanges)
{
  class Power : public CApplicationPowerHandling
  {
  public:
    using CApplicationPowerHandling::SetScreenSaverActive;
    using CApplicationPowerHandling::SetScreenSaverId;
  };
  CScopedImageWakePort port;
  Power power;
  CAdvancedSettings settings;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  power.SetScreenSaverId("screensaver.xbmc.builtin.dim");
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(power.IsDimScreenSaverActive());
  generation = work.SnapshotGuiWork();
  power.SetScreenSaverActive(true);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(power.IsDimScreenSaverActive());
  generation = work.SnapshotGuiWork();
  power.SetScreenSaverActive(true);
  power.SetScreenSaverId("screensaver.xbmc.builtin.dim");
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  power.SetScreenSaverId("screensaver.xbmc.builtin.black");
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(power.IsDimScreenSaverActive());
  generation = work.SnapshotGuiWork();
  power.SetScreenSaverActive(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(power.IsDimScreenSaverActive());
  generation = work.SnapshotGuiWork();
  settings.SetLogLevel(LOG_LEVEL_DEBUG);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  settings.SetLogLevel(LOG_LEVEL_DEBUG_FREEMEM);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  settings.SetLogLevel(LOG_LEVEL_DEBUG_FREEMEM);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  settings.SetLogLevel(LOG_LEVEL_NORMAL);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, MouseVisibilityPublishesActivationWithoutRepeatedWakes)
{
  CScopedImageWakePort port;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CMouseStat mouse;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  mouse.SetActive(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(mouse.IsActive());
  generation = work.SnapshotGuiWork();
  mouse.SetActive(false);
  mouse.SetEnabled(false);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  mouse.SetEnabled(true);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(mouse.IsActive());
  generation = work.SnapshotGuiWork();
  mouse.SetActive(true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  mouse.SetEnabled(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(mouse.IsActive());
}

TEST(TestGUIProcessingObservation, CacheLevelAndBufferingHaveDistinctWakeAuthority)
{
  using Change = SPlayerState::GuiCacheChange;
  SPlayerState oldState;
  oldState.cache_level = 0.421;
  SPlayerState candidate = oldState;
  candidate.cache_level = 0.429;
  EXPECT_EQ(oldState.ClassifyGuiCacheChange(candidate), Change::NONE);
  candidate.cache_level = 0.431;
  EXPECT_EQ(oldState.ClassifyGuiCacheChange(candidate), Change::ROUTINE_LEVEL);
  candidate.caching = true;
  EXPECT_EQ(oldState.ClassifyGuiCacheChange(candidate), Change::IMMEDIATE);
  EXPECT_EQ(candidate.ClassifyGuiCacheChange(oldState), Change::IMMEDIATE);
  oldState.caching = true;
  EXPECT_EQ(oldState.ClassifyGuiCacheChange(candidate), Change::IMMEDIATE);
  oldState.caching = candidate.caching = false;
  candidate.isInMenu = true;
  EXPECT_EQ(oldState.ClassifyGuiCacheChange(candidate), Change::IMMEDIATE);
}

TEST(TestGUIProcessingObservation, VideoMetadataLabelsAndSkinBooleanPublish)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CScopedImageWakePort port;
  CGUIInfoManager info;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  CFileItem item;
  item.GetVideoInfoTag()->m_strTitle = "Published title";
  item.GetVideoInfoTag()->SetYear(2026);
  info.UpdateCurrentItem(item);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  const auto checkLabel = [&](int id, const std::string& expected)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(info.GetLabel(id, WINDOW_ID), expected);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  };
  checkLabel(VIDEOPLAYER_TITLE, "Published title");
  checkLabel(VIDEOPLAYER_YEAR, "2026");
  info.ResetCurrentItem();
  checkLabel(VIDEOPLAYER_YEAR, "");
  checkLabel(VIDEOPLAYER_TITLE, "");

  ADDON::CSkinSettingBool setting;
  generation = work.SnapshotGuiWork();
  setting.SetValue(false);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  setting.SetValue(true);
  EXPECT_TRUE(setting.GetValue());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  setting.SetValue(true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  setting.SetValue(false);
  EXPECT_FALSE(setting.GetValue());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
}


TEST(TestGUIProcessingObservation, SkinStringPublishesOnlyEffectiveChanges)
{
  CScopedImageWakePort port;
  ADDON::CSkinSettingString setting;
  auto& work = port.current->WorkAvailable();
  auto generation = work.SnapshotGuiWork();
  setting.SetValue({});
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  setting.SetValue("first");
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  const auto retained = setting.GetValue();
  generation = work.SnapshotGuiWork();
  setting.SetValue("first");
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  setting.SetValue("second");
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_EQ(retained, "first");
  EXPECT_EQ(setting.GetValue(), "second");

  CXBMCTinyXML xml;
  ASSERT_TRUE(xml.Parse(std::string{R"(<setting id="test" type="string">third</setting>)"}));
  ASSERT_NE(xml.RootElement(), nullptr);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(setting.Deserialize(xml.RootElement()));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_EQ(setting.GetValue(), "third");
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(setting.Deserialize(xml.RootElement()));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(setting.Deserialize(nullptr));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(setting.GetValue().empty());
}

TEST(TestGUIProcessingObservation, SkinStringReadsAndJsonRpcSharePublicationAuthority)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CScopedImageWakePort port;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;

  class TestSkin : public ADDON::CSkinInfo
  {
  public:
    using ADDON::CSkinInfo::CSkinInfo;
    using ADDON::CSkinInfo::SettingsFromXML;
  };
  CXBMCTinyXML2 addonXml;
  ASSERT_TRUE(addonXml.Parse(std::string{R"(<addon id="skin.test.notification" name="Skin notification test" version="1.0.0">
    <extension point="xbmc.gui.skin"/>
    <extension point="xbmc.addon.metadata"><platform>all</platform></extension>
  </addon>)"}));
  auto addon = ADDON::CAddonInfoBuilder::Generate(addonXml.RootElement(), ADDON::RepositoryDirInfo{});
  ASSERT_NE(addon, nullptr);
  auto skin = std::make_shared<TestSkin>(addon, RESOLUTION_INFO());
  CXBMCTinyXML settings;
  ASSERT_TRUE(settings.Parse(std::string{R"(<settings><setting id="test" type="string">17</setting></settings>)"}));
  ASSERT_TRUE(skin->SettingsFromXML(settings, false));
  gui.SetSkinInfo(skin);
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  const auto label = info.TranslateString("Skin.String(test)");
  const auto numeric = info.TranslateString("Skin.Numeric(test)");
  ASSERT_GT(label, 0);
  ASSERT_GT(numeric, 0);
  auto present = info.Register("Skin.String(test)", WINDOW_ID);
  auto equal = info.Register("Skin.String(test,17)", WINDOW_ID);
  ASSERT_TRUE(present);
  ASSERT_TRUE(equal);
  auto emptyWrapper = info.Register("String.IsEmpty(Skin.String(test))", WINDOW_ID);
  auto equalWrapper = info.Register("String.IsEqual(Skin.String(test),17)", WINDOW_ID);
  auto dynamicWrapper =
      info.Register("String.IsEqual(Skin.String(test),Skin.String(test))", WINDOW_ID);
  ASSERT_TRUE(emptyWrapper);
  ASSERT_TRUE(equalWrapper);
  ASSERT_TRUE(dynamicWrapper);
  const auto check = [&](const std::string& expected, int expectedNumber, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(info.GetLabel(label, WINDOW_ID), expected);
    int number = 0;
    EXPECT_TRUE(info.GetInt(number, numeric, WINDOW_ID));
    EXPECT_EQ(number, expectedNumber);
    EXPECT_EQ(present->Get(WINDOW_ID), !expected.empty());
    EXPECT_EQ(equal->Get(WINDOW_ID), expected == "17");
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto checkWrappers = [&](const std::string& expected, bool complete)
  {
    {
      info.ResetCache();
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_EQ(emptyWrapper->Get(WINDOW_ID), expected.empty());
      EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
    }
    {
      info.ResetCache();
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_EQ(equalWrapper->Get(WINDOW_ID), expected == "17");
      EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
    }
    {
      info.ResetCache();
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_TRUE(dynamicWrapper->Get(WINDOW_ID));
      EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
    }
  };
  check("17", 17, true);
  checkWrappers("17", true);

  CXBMCTinyXML itemXml;
  ASSERT_TRUE(itemXml.Parse(std::string{
      R"(<item><label>$INFO[Skin.String(test)]</label><property name="id">$INFO[Skin.String(test)]</property></item>)"}));
  ASSERT_NE(itemXml.RootElement(), nullptr);
  CGUIStaticItem staticItem(itemXml.RootElement(), WINDOW_ID);
  EXPECT_EQ(staticItem.GetLabel(), "17");
  EXPECT_EQ(staticItem.GetProperty("id").asString(), "17");
  EXPECT_FALSE(staticItem.UpdateProperties(WINDOW_ID));

  class CClockedStaticProvider : public CStaticListProvider
  {
  public:
    using CStaticListProvider::CStaticListProvider;
    using CStaticListProvider::UpdateAt;
  };
  CXBMCTinyXML contentXml;
  ASSERT_TRUE(contentXml.Parse(std::string{
      R"(<content><item><label>Menu</label><property name="id">$INFO[Skin.String(test)]</property></item></content>)"}));
  CClockedStaticProvider timedProvider(contentXml.RootElement(), WINDOW_ID);
  const auto start = std::chrono::steady_clock::time_point{};
  const auto interval = std::chrono::seconds(1);
  std::vector<std::shared_ptr<CGUIListItem>> timedItems;
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(timedProvider.UpdateAt(true, start));
    EXPECT_EQ(scope.GetObservation().earliestDeadline, start + interval);
    EXPECT_FALSE(timedProvider.ItemPropertiesChanged());
  }
  timedProvider.Fetch(timedItems);
  ASSERT_EQ(timedItems.size(), 1u);
  EXPECT_EQ(timedItems.front()->GetProperty("id").asString(), "17");
  CXBMCTinyXML constantXml;
  ASSERT_TRUE(constantXml.Parse(std::string{
      R"(<content><item><label>Menu</label><property name="id">movies</property></item></content>)"}));
  CClockedStaticProvider constantProvider(constantXml.RootElement(), WINDOW_ID);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(constantProvider.UpdateAt(true, start));
    EXPECT_FALSE(scope.GetObservation().earliestDeadline);
  }

  auto generation = work.SnapshotGuiWork();
  CVariant params(CVariant::VariantTypeObject);
  CVariant result;
  params["setting"] = "test";
  params["value"] = "23";
  ASSERT_EQ(JSONRPC::CSettingsOperations::SetSkinSettingValue("", nullptr, nullptr, params, result),
            JSONRPC::OK);
  EXPECT_EQ(result.asString(), "23");
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check("23", 23, true);
  checkWrappers("23", true);
  EXPECT_TRUE(staticItem.UpdateProperties(WINDOW_ID));
  EXPECT_EQ(staticItem.GetLabel(), "23");
  EXPECT_EQ(staticItem.GetProperty("id").asString(), "23");
  EXPECT_FALSE(staticItem.UpdateProperties(WINDOW_ID));
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(timedProvider.UpdateAt(false, start + std::chrono::milliseconds(999)));
    EXPECT_EQ(scope.GetObservation().earliestDeadline, start + interval);
    EXPECT_FALSE(timedProvider.ItemPropertiesChanged());
    EXPECT_EQ(timedItems.front()->GetProperty("id").asString(), "17");
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(timedProvider.UpdateAt(false, start + interval));
    EXPECT_EQ(scope.GetObservation().earliestDeadline, start + 2 * interval);
    EXPECT_TRUE(timedProvider.ItemPropertiesChanged());
    EXPECT_EQ(timedItems.front()->GetProperty("id").asString(), "23");
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(timedProvider.UpdateAt(false, start + 2 * interval));
    EXPECT_EQ(scope.GetObservation().earliestDeadline, start + 3 * interval);
    EXPECT_FALSE(timedProvider.ItemPropertiesChanged());
  }

  generation = work.SnapshotGuiWork();
  ASSERT_EQ(JSONRPC::CSettingsOperations::SetSkinSettingValue("", nullptr, nullptr, params, result),
            JSONRPC::OK);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int, const CGUIInfo&, std::string*) const override
    {
      return false;
    }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  check("23", 23, false);
  checkWrappers("23", false);
  providers.UnregisterProvider(&foreign);
  check("23", 23, true);
  checkWrappers("23", true);
  auto setting = std::dynamic_pointer_cast<ADDON::CSkinSettingString>(skin->GetSkinSetting("test"));
  ASSERT_NE(setting, nullptr);
  generation = work.SnapshotGuiWork();
  setting->SetValue({});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check("", -1, true);
  checkWrappers("", true);
}

TEST(TestGUIProcessingObservation, ResourceSnapshotAcquisitionOwnsRacingPublication)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using KODI::UTILS::ResourceTelemetryStore;
  ResourceTelemetryStore store;
  int acquisitions = 0;
  const auto acquire = [&]
  {
    ++acquisitions;
    return store.AcquireGuiSnapshot();
  };
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(GUIProcessingObservationScope::HasResourceSnapshotObservation());
    EXPECT_EQ(GUIProcessingObservationScope::ResourceSnapshotForTraversal(acquire), nullptr);
    EXPECT_TRUE(GUIProcessingObservationScope::HasResourceSnapshotObservation());
    EXPECT_TRUE(store.Publish({}));
    EXPECT_FALSE(store.Publish({}));
    EXPECT_EQ(GUIProcessingObservationScope::ResourceSnapshotForTraversal(acquire), nullptr);
    EXPECT_EQ(acquisitions, 1);
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    const auto observed = GUIProcessingObservationScope::ResourceSnapshotForTraversal(acquire);
    ASSERT_TRUE(observed);
    EXPECT_TRUE(store.Publish({}));
    EXPECT_NE(store.GetSnapshot(), observed);
    EXPECT_EQ(GUIProcessingObservationScope::ResourceSnapshotForTraversal(acquire), observed);
    EXPECT_EQ(acquisitions, 2);
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(GUIProcessingObservationScope::ResourceSnapshotForTraversal(acquire),
              store.GetSnapshot());
    EXPECT_EQ(acquisitions, 3);
  }
}

TEST(TestGUIProcessingObservation, NativeHomeDirectoryAbsenceUsesPublishedWindowRoutes)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  struct AnnouncementRegistration
  {
    std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> previous =
        CServiceBroker::GetAnnouncementManager();
    AnnouncementRegistration()
    {
      CServiceBroker::RegisterAnnouncementManager(
          std::make_shared<ANNOUNCEMENT::CAnnouncementManager>());
    }
    ~AnnouncementRegistration()
    {
      if (previous)
        CServiceBroker::RegisterAnnouncementManager(previous);
      else
        CServiceBroker::UnregisterAnnouncementManager();
    }
  } announcementRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& providers = info.GetInfoProviders();
  auto& work = port.current->WorkAvailable();
  constexpr int mediaId = 5102;
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup()
    {
      for (int id : {WINDOW_HOME, 5102})
        if (manager.GetWindow(id))
          manager.Remove(id);
    }
  } cleanup{manager};
  auto* home = new CGUIWindowHome;
  ASSERT_TRUE(manager.Add(home));
  const auto check = [&](const std::string& text, int context, bool expected, bool complete)
  {
    auto expression = info.Register(text, context);
    ASSERT_TRUE(expression);
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(context), expected) << text;
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete) << text;
  };
  check("String.IsEmpty(Container.ShowTitle)", WINDOW_HOME, true, true);
  check("String.IsEmpty(Container.PluginCategory)", WINDOW_HOME, true, true);
  check("String.IsEqual(Container.ShowTitle,Container.FolderName)", WINDOW_HOME, true, true);
  check("Container.Filtered", WINDOW_HOME, false, true);
  check("Container.SortMethod(1)", WINDOW_HOME, false, true);

  auto* list = new CGUIListContainer(WINDOW_HOME, CHILD_ID, 0, 0, 100, 100,
                                     VERTICAL, CScroller(0), 0);
  home->AddControl(list);
  list->SetFocus(true);
  CGUIMessage focused(GUI_MSG_FOCUSED, WINDOW_HOME, CHILD_ID);
  ASSERT_TRUE(home->OnMessage(focused));
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    bool value = true;
    ASSERT_TRUE(providers.GetBool(value, nullptr, WINDOW_HOME, CGUIInfo(CONTAINER_SCROLLING)));
    EXPECT_FALSE(value);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  const auto generation = work.SnapshotGuiWork();
  ASSERT_TRUE(manager.Add(new CEmptyParentMediaWindow(1)));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check("String.IsEmpty(Container.ShowTitle)", mediaId, true, false);
  check("String.IsEmpty(Container.PluginCategory)", mediaId, true, false);
  manager.Remove(mediaId);
  check("String.IsEmpty(Container.ShowTitle)", mediaId, true, true);

  class ForeignWindow : public CGUIWindow
  {
  public:
    ForeignWindow() : CGUIWindow(5102, "") {}
  };
  ASSERT_TRUE(manager.Add(new ForeignWindow));
  check("String.IsEmpty(Container.ShowTitle)", mediaId, true, false);
}

TEST(TestGUIProcessingObservation, NativeHomeObservationRetiresOnlyCompleteMaintenance)
{
  using namespace std::chrono_literals;
  using KODI::GUILIB::GUIProcessingObservation;
  using KODI::GUILIB::GUIProcessingObservationScope;
  using KODI::APPLICATION::CanReuseFullscreenGuiObservation;
  using KODI::APPLICATION::FullscreenGuiMaintenanceDeadline;
  class NativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
    const std::string GetName() override { return "wayland-vulkan"; }
  };
  NativeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  struct AnnouncementRegistration
  {
    std::shared_ptr<ANNOUNCEMENT::CAnnouncementManager> previous =
        CServiceBroker::GetAnnouncementManager();
    AnnouncementRegistration()
    {
      CServiceBroker::RegisterAnnouncementManager(
          std::make_shared<ANNOUNCEMENT::CAnnouncementManager>());
    }
    ~AnnouncementRegistration()
    {
      if (previous)
        CServiceBroker::RegisterAnnouncementManager(previous);
      else
        CServiceBroker::UnregisterAnnouncementManager();
    }
  } announcements;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_HOME); }
  } cleanup{manager};
  ASSERT_TRUE(manager.Add(new CGUIWindowHome));
  EXPECT_TRUE(manager.CanObserveCompleteInformationDependencies(WINDOW_HOME));
  EXPECT_FALSE(manager.CanObserveCompleteInformationDependencies(WINDOW_INVALID));

  const auto start = GUIProcessingObservation::Clock::time_point{};
  const auto generation = uint64_t{7};
  const auto collect = [&](bool unknown, bool timed, bool nested)
  {
    GUIProcessingObservationScope scope(
        std::nullopt, manager.CanObserveCompleteInformationDependencies(WINDOW_HOME));
    if (unknown)
      GUIProcessingObservationScope::ObserveUnnotifiedInformation();
    if (timed)
      GUIProcessingObservationScope::ObserveDeadline(start + 1s);
    if (nested)
    {
      GUIProcessingObservationScope inner;
    }
    return scope.GetObservation();
  };
  const auto quiet = collect(false, false, false);
  EXPECT_TRUE(quiet.informationDependenciesComplete);
  const auto quietDeadline = FullscreenGuiMaintenanceDeadline(quiet, start);
  EXPECT_FALSE(quietDeadline);
  EXPECT_TRUE(CanReuseFullscreenGuiObservation(quiet, quietDeadline, start + 2s,
                                               true, generation, generation));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(quiet, quietDeadline, start + 2s,
                                                true, generation, generation + 1));
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(quiet, quietDeadline, start + 2s,
                                                false, generation, generation));

  const auto timed = collect(false, true, false);
  const auto deadline = FullscreenGuiMaintenanceDeadline(timed, start);
  EXPECT_EQ(deadline, start + 1s);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(timed, deadline, start + 1s,
                                                true, generation, generation));
  const auto incomplete = collect(true, true, false);
  EXPECT_FALSE(incomplete.informationDependenciesComplete);
  EXPECT_EQ(FullscreenGuiMaintenanceDeadline(incomplete, start), start + 32ms);
  const auto nested = collect(false, false, true);
  EXPECT_TRUE(nested.skippedOrNestedTraversal);
  EXPECT_FALSE(CanReuseFullscreenGuiObservation(nested, std::nullopt, start,
                                                true, generation, generation));
  {
    CTestWinSystem legacy;
    CScopedWinSystemRegistration legacyRegistration(legacy);
    EXPECT_FALSE(manager.CanObserveCompleteInformationDependencies(WINDOW_HOME));
  }
  manager.Remove(WINDOW_HOME);
  ASSERT_TRUE(manager.Add(new CTestAnimatedWindow(WINDOW_HOME, true)));
  EXPECT_FALSE(manager.CanObserveCompleteInformationDependencies(WINDOW_HOME));
}

TEST(TestGUIProcessingObservation, AbsentContainerContentUsesWindowAuthority)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  constexpr int mediaId = 5102;
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup()
    {
      if (manager.GetWindow(5102))
        manager.Remove(5102);
    }
  } cleanup{manager};
  auto expression = info.Register("Container.Content(movies)", mediaId);
  auto negated = info.Register("!Container.Content(movies)", mediaId);
  ASSERT_TRUE(expression);
  ASSERT_TRUE(negated);
  const auto check = [&](bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(expression->Get(mediaId));
    EXPECT_TRUE(negated->Get(mediaId));
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(true);
  auto generation = work.SnapshotGuiWork();
  ASSERT_TRUE(manager.Add(new CEmptyParentMediaWindow(1)));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false); // An empty real media window is not an absent content producer.
  generation = work.SnapshotGuiWork();
  manager.Remove(mediaId);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true);
}


TEST(TestGUIProcessingObservation, DecisiveListExpressionDoesNotInheritIrrelevantItemDependency)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& info = gui.GetInfoManager();
  CFileItem item;
  item.SetFolder(true);
  const auto check = [&](const char* text, const CGUIListItem* listItem, bool expected, bool complete)
  {
    SCOPED_TRACE(::testing::Message() << text << " explicit item=" << (listItem != nullptr));
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression);
    ASSERT_TRUE(expression->ListItemDependent());
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID, listItem), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  info.ResetCache();
  check("ListItem.IsFolder+false", &item, false, true);
  // The first true operand short-circuits OR. An unqualified list-item
  // witness cannot be replaced by an operand that was never evaluated.
  check("ListItem.IsFolder|true", &item, true, false);
  check("true|ListItem.IsFolder", &item, true, true);
  // When the list-item operand is false, the qualified true operand is
  // actually evaluated and can replace the incomplete witness.
  CFileItem nonFolder;
  nonFolder.SetFolder(false);
  info.ResetCache();
  check("ListItem.IsFolder|true", &nonFolder, true, true);
  check("ListItem.IsFolder+true", &item, true, false);
  check("ListItem.IsFolder", &item, true, false);
  // A context-only cache value must not be overwritten by an explicit item
  // and then reused after the item goes away without a cache reset.
  check("ListItem.IsFolder+true", nullptr, false, false);
  check("ListItem.IsFolder+true", &item, true, false);
  check("ListItem.IsFolder+true", nullptr, false, false);
  // An irrelevant list-item operand must not poison a qualified decisive
  // container/window condition in the same expression.
  check("!String.IsEqual(ListItem.DBType,musicvideo)+"
        "[Container.Content(albums)|Window.IsActive(music)]", nullptr, false, true);

  // Inspect each operand independently after the original assertions.
  const auto inspect = [&](const char* text, bool expected, bool complete)
  {
    SCOPED_TRACE(text);
    info.ResetCache();
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression);
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  inspect("Container.Content(albums)", false, true);
  inspect("Window.IsActive(music)", false, true);
  inspect("[Container.Content(albums)|Window.IsActive(music)]", false, true);
  inspect("!String.IsEqual(ListItem.DBType,musicvideo)", true, false);
}

TEST(TestGUIProcessingObservation, NativeGpuTemperatureUsesResourcePublicationAuthority)
{
  using namespace KODI::GUILIB::GUIINFO;
  using KODI::GUILIB::GUIProcessingObservationScope;
  using KODI::UTILS::ResourceTelemetrySnapshot;
  CScopedSettingsComponentRegistration settingsRegistration;
  auto settings = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings();
  settings->m_gpuTempCmd.clear();
  CSystemGUIInfo system;
  const CGUIInfo query(SYSTEM_RESOURCE_GRID_CURRENT, "gputemperature");
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(system.ObserveResourceInformation(query));
    GUIProcessingObservationScope::ResourceSnapshotForTraversal([]
    {
      return std::shared_ptr<const ResourceTelemetrySnapshot>{};
    });
    std::string value;
    EXPECT_TRUE(system.GetLabel(value, nullptr, WINDOW_ID, query, nullptr));
    EXPECT_TRUE(system.ObserveResourceInformation(query));
    EXPECT_TRUE(scope.GetObservation().earliestDeadline.has_value());
  }
  // Test classification only: never execute a custom temperature command.
  settings->m_gpuTempCmd = "unused-test-command";
  auto gpu = CGPUInfo::GetGPUInfo();
  if (gpu && gpu->HasCustomTemperatureCommandConfigured())
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    GUIProcessingObservationScope::ResourceSnapshotForTraversal([]
    {
      return std::shared_ptr<const ResourceTelemetrySnapshot>{};
    });
    EXPECT_FALSE(system.ObserveResourceInformation(query));
  }
}

TEST(TestGUIProcessingObservation, MeasuredSettingsUsePublishedValueChanges)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CScopedImageWakePort port;
  CScopedSettingsComponentRegistration settingsRegistration;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& work = port.current->WorkAvailable();
  auto& info = gui.GetInfoManager();
  auto* manager = CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager();
  auto section = std::make_shared<CSettingSection>("published", manager);
  auto category = std::make_shared<CSettingCategory>("test", manager);
  auto group = std::make_shared<CSettingGroup>("test", manager);
  auto games = std::make_shared<CSettingBool>("gamesgeneral.enable", 0, false, manager);
  auto stereo = std::make_shared<CSettingInt>("videoscreen.stereoscopicmode", 0, 0, manager);
  auto unrelated = std::make_shared<CSettingBool>("test.unrelated", 0, false, manager);
  ASSERT_TRUE(manager->AddSetting(games, section, category, group));
  ASSERT_TRUE(manager->AddSetting(stereo, section, category, group));
  ASSERT_TRUE(manager->AddSetting(unrelated, section, category, group));
  auto gamesCondition = info.Register("System.GetBool(gamesgeneral.enable)", WINDOW_ID);
  auto stereoCondition = info.Register("Integer.IsGreater(System.StereoscopicMode,0)", WINDOW_ID);
  auto otherCondition = info.Register("System.GetBool(test.unrelated)", WINDOW_ID);
  ASSERT_TRUE(gamesCondition);
  ASSERT_TRUE(stereoCondition);
  ASSERT_TRUE(otherCondition);
  const auto check = [&](const auto& condition, bool expected, bool complete = true)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(condition->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto changes = [&](const auto& mutate)
  {
    const auto generation = work.SnapshotGuiWork();
    mutate();
    EXPECT_GT(work.SnapshotGuiWork(), generation);
  };
  check(gamesCondition, false);
  check(stereoCondition, false);
  check(otherCondition, false, false);
  changes([&] { games->SetDefault(true); });
  check(gamesCondition, true);
  changes([&] { stereo->SetDefault(2); });
  check(stereoCondition, true);
  auto generation = work.SnapshotGuiWork();
  games->SetDefault(true);
  stereo->SetDefault(2);
  EXPECT_TRUE(games->SetValue(true));
  EXPECT_TRUE(stereo->SetValue(2));
  EXPECT_TRUE(unrelated->SetValue(true));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  // Deserialization changes the live value without OnSettingChanged.
  TiXmlElement boolNode("setting");
  auto* boolDefault = new TiXmlElement("default");
  boolDefault->LinkEndChild(new TiXmlText("false"));
  boolNode.LinkEndChild(boolDefault);
  changes([&] { ASSERT_TRUE(games->Deserialize(&boolNode, true)); });
  check(gamesCondition, false);
  TiXmlElement intNode("setting");
  auto* intDefault = new TiXmlElement("default");
  intDefault->LinkEndChild(new TiXmlText("0"));
  intNode.LinkEndChild(intDefault);
  changes([&] { ASSERT_TRUE(stereo->Deserialize(&intNode, true)); });
  check(stereoCondition, false);

  // Reference-definition merging is another path that bypasses the callback.
  auto boolDefinition = std::make_shared<CSettingBool>("test.bool", 0, false);
  auto intDefinition = std::make_shared<CSettingInt>("test.int", 0, 0);
  ASSERT_TRUE(boolDefinition->SetValue(true));
  ASSERT_TRUE(intDefinition->SetValue(2));
  changes([&] { games->MergeDetails(*boolDefinition); });
  changes([&] { stereo->MergeDetails(*intDefinition); });
  check(gamesCondition, true);
  check(stereoCondition, true);
  changes([&] { ASSERT_TRUE(games->SetValue(false)); });
  changes([&] { ASSERT_TRUE(stereo->SetValue(0)); });
  check(gamesCondition, false);
  check(stereoCondition, false);
  changes([&] { games->SetReferencedId("test.unrelated"); });
  check(gamesCondition, true, false);
  changes([&] { games->SetReferencedId(""); });
  check(gamesCondition, false);
  changes([&] { manager->Clear(); });
  check(gamesCondition, false, false);
  check(stereoCondition, false, false);
}

#if defined(HAS_OPTICAL_DRIVE) && !defined(TARGET_WINDOWS)
namespace MEDIA_DETECT
{
struct CDiscPresenceGuiDependencyTestAccess
{
  static void Publish(DriveState state) { CDetectDVDMedia::PublishDriveState(state); }
};
} // namespace MEDIA_DETECT

TEST(TestGUIProcessingObservation, DiscPresenceUsesPublishedDriveState)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using MEDIA_DETECT::CDetectDVDMedia;
  using Access = MEDIA_DETECT::CDiscPresenceGuiDependencyTestAccess;
  CScopedImageWakePort port;
  auto& work = port.current->WorkAvailable();
  // Restore the static drive observation even when an assertion fails.
  struct RestoreDrive
  {
    DriveState previous{CDetectDVDMedia::GetDriveState()};
    ~RestoreDrive() { Access::Publish(previous); }
  } restoreDrive;
  class TestServices : public CServiceManager
  {
  public:
    TestServices() { m_mediaManager = std::make_unique<CMediaManager>(); }
  };
  struct RestoreServices
  {
    RestoreServices() : previous(std::move(g_application.m_ServiceManager))
    {
      g_application.m_ServiceManager = std::make_unique<TestServices>();
    }
    ~RestoreServices()
    {
      g_application.m_ServiceManager.reset();
      g_application.m_ServiceManager = std::move(previous);
    }
    std::unique_ptr<CServiceManager> previous;
  } restoreServices;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& info = gui.GetInfoManager();
  auto condition = info.Register("System.HasMediaDVD", WINDOW_ID);
  ASSERT_TRUE(condition);
  const auto check = [&](bool expected)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(condition->Get(WINDOW_ID), expected);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  };
  Access::Publish(DriveState::CLOSED_NO_MEDIA);
  check(false);
  auto generation = work.SnapshotGuiWork();
  Access::Publish(DriveState::OPEN);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  std::thread worker([] { Access::Publish(DriveState::CLOSED_MEDIA_PRESENT); });
  worker.join();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true);
  generation = work.SnapshotGuiWork();
  Access::Publish(DriveState::CLOSED_MEDIA_PRESENT);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  Access::Publish(DriveState::NOT_READY);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false);
}
#endif

TEST(TestGUIProcessingObservation, AudioLanguageUsesPublishedAVSnapshot)
{
  using namespace KODI::GUILIB::GUIINFO;
  using KODI::GUILIB::GUIProcessingObservationScope;
  CScopedImageWakePort port;
  auto& work = port.current->WorkAvailable();
  CDataCacheCore cache;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  auto& info = gui.GetInfoManager();
  auto& providers = info.GetInfoProviders();
  AudioStreamInfo audio;
  const auto check = [&](const char* expression, bool expected, bool complete = true)
  {
    SCOPED_TRACE(expression);
    const auto condition = info.Register(expression, WINDOW_ID);
    ASSERT_TRUE(condition);
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(condition->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto publish = [&](const char* language)
  {
    audio.language = KODI::UTILS::CLanguageTag::Parse(language);
    const auto generation = work.SnapshotGuiWork();
    cache.SignalAudioInfoChange();
    EXPECT_GT(work.SnapshotGuiWork(), generation);
    const auto pendingGeneration = work.SnapshotGuiWork();
    cache.SignalAudioInfoChange();
    EXPECT_EQ(work.SnapshotGuiWork(), pendingGeneration);
    EXPECT_TRUE(cache.HasAVInfoChanges());
    EXPECT_FALSE(cache.HasAVInfoChanges());
    // Model owner adoption through the real provider entry point. The owner
    // consumes the mailbox before the next GUI evaluation/cache reset.
    providers.UpdateAVInfo(audio, VideoStreamInfo{}, SubtitleStreamInfo{});
  };
  publish("eng");
  check("String.IsEqual(VideoPlayer.AudioLanguage,eng)", true);
  check("String.IsEmpty(VideoPlayer.AudioLanguage)", false);
  publish("fra");
  check("String.IsEqual(VideoPlayer.AudioLanguage,eng)", false);
  check("String.IsEqual(VideoPlayer.AudioLanguage,fre)", true);
  audio = AudioStreamInfo{};
  providers.UpdateAVInfo(audio, VideoStreamInfo{}, SubtitleStreamInfo{});
  // Preserve the library's default language-tag semantics rather than
  // assuming its representation for an unknown language is always empty.
  check("String.IsEmpty(VideoPlayer.AudioLanguage)", audio.language.AsIso6392B().empty());

  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int, const CGUIInfo&, std::string*) const override
    { return false; }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  providers.RegisterProvider(&foreign, false);
  check("String.IsEmpty(VideoPlayer.AudioLanguage)", audio.language.AsIso6392B().empty(), false);
  providers.UnregisterProvider(&foreign);
}

TEST(TestGUIProcessingObservation, EnabledAddonMembershipUsesPublishedState)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CScopedImageWakePort port;
  auto& work = port.current->WorkAvailable();
  class TestServices : public CServiceManager
  {
  public:
    TestServices() { m_addonMgr = std::make_unique<ADDON::CAddonMgr>(); }
  };
  struct RestoreServices
  {
    RestoreServices() : previous(std::move(g_application.m_ServiceManager))
    {
      g_application.m_ServiceManager = std::make_unique<TestServices>();
    }
    ~RestoreServices()
    {
      g_application.m_ServiceManager.reset();
      g_application.m_ServiceManager = std::move(previous);
    }
    std::unique_ptr<CServiceManager> previous;
  } restore;
  auto& manager = CServiceBroker::GetAddonMgr();
  CGUIInfoManager info;
  auto expression = info.Register("System.AddonIsEnabled(skin.test.membership)", WINDOW_ID);
  ASSERT_TRUE(expression);
  const auto check = [&](bool expected)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  };
  CXBMCTinyXML2 xml;
  ASSERT_TRUE(xml.Parse(std::string{R"(<addon id="skin.test.membership" name="Membership test" version="1.0.0">
    <extension point="xbmc.gui.skin"/>
    <extension point="xbmc.addon.metadata"><platform>all</platform></extension>
  </addon>)"}));
  auto addon = ADDON::CAddonInfoBuilder::Generate(xml.RootElement(), ADDON::RepositoryDirInfo{});
  ASSERT_NE(addon, nullptr);
  ADDON::AddonInfoMap installed{{"skin.test.membership", addon}};
  // The disabled reason itself is not part of the observed boolean.
  const auto disabled = static_cast<ADDON::AddonDisabledReason>(0);
  using Access = ADDON::CAddonMgrGuiDependencyTestAccess;
  check(false);
  auto generation = work.SnapshotGuiWork();
  Access::Replace(manager, installed, {});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true);
  generation = work.SnapshotGuiWork();
  Access::Replace(manager, installed, {});
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  Access::Replace(manager, installed, {{"skin.test.membership", disabled}});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false);
  generation = work.SnapshotGuiWork();
  Access::Replace(manager, {}, {});
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  check(false);
  Access::Replace(manager, installed, {});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true);
  generation = work.SnapshotGuiWork();
  Access::Replace(manager, {}, {});
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false);
}

TEST(TestGUIProcessingObservation, ProfileCountAndStereoUsePublishedState)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace XFILE;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedImageWakePort port;
  auto& work = port.current->WorkAvailable();
  auto profiles = CServiceBroker::GetSettingsComponent()->GetProfileManager();
  // Never write the real profile database (or the shared test profile database).
  const auto temporary = std::filesystem::temp_directory_path() /
      ("kodi-profile-observation-" + std::to_string(
          std::chrono::steady_clock::now().time_since_epoch().count()));
  ASSERT_TRUE(std::filesystem::create_directory(temporary));
  struct ProfilePathCleanup
  {
    std::filesystem::path temporary;
    std::string master{CSpecialProtocol::TranslatePath("special://masterprofile/")};
    std::string profile{CSpecialProtocol::TranslatePath("special://profile/")};
    ~ProfilePathCleanup()
    {
      CSpecialProtocol::SetMasterProfilePath(master);
      CSpecialProtocol::SetProfilePath(profile);
      std::error_code error;
      std::filesystem::remove_all(temporary, error);
    }
  } profilePath{temporary};
  CSpecialProtocol::SetMasterProfilePath(temporary.string());
  CGUIInfoManager info;
  const auto check = [&](const char* text, bool expected)
  {
    SCOPED_TRACE(text);
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression);
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  };
  check("Integer.IsGreater(System.ProfileCount,1)", false);
  auto generation = work.SnapshotGuiWork();
  profiles->AddProfile(CProfile(temporary.string(), "Master", 0));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check("Integer.IsGreater(System.ProfileCount,1)", false);
  generation = work.SnapshotGuiWork();
  profiles->AddProfile(CProfile("second", "Second", 1));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check("Integer.IsGreater(System.ProfileCount,1)", true);
  generation = work.SnapshotGuiWork();
  profiles->Clear();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check("Integer.IsGreater(System.ProfileCount,1)", false);

  auto& cache = CServiceBroker::GetDataCacheCore();
  struct RestoreStereo
  {
    CDataCacheCore& cache;
    std::string mode;
    ~RestoreStereo() { cache.SetVideoStereoMode(mode); }
  } restore{cache, cache.GetVideoStereoMode()};
  cache.SetVideoStereoMode("");
  check("VideoPlayer.IsStereoscopic", false);
  generation = work.SnapshotGuiWork();
  cache.SetVideoStereoMode("left_right");
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check("VideoPlayer.IsStereoscopic", true);
  generation = work.SnapshotGuiWork();
  cache.SetVideoStereoMode("top_bottom");
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  check("VideoPlayer.IsStereoscopic", true);
  cache.SetVideoStereoMode("");
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check("VideoPlayer.IsStereoscopic", false);

  CDataCacheCore local;
  local.SetVideoStereoMode("left_right");
  generation = work.SnapshotGuiWork();
  local.Reset();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(local.GetVideoStereoMode().empty());
}

TEST(TestGUIProcessingObservation, ObservedPlaybackTimingWakesOnlyForVisibleChanges)
{
  CScopedImageWakePort port;
  CDataCacheCore cache;
  auto& work = port.current->WorkAvailable();
  PlaybackTimeSnapshot timing{0, 1000, 0, 10000, 2, 1, 20.0f};
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  auto generation = work.SnapshotGuiWork();
  timing.current = 1200;
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_EQ(work.SnapshotGuiWork(), generation); // no observed timing consumer

  EXPECT_EQ(cache.GetPlayTime(true), 1200);
  timing.current = 1400;
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_EQ(work.SnapshotGuiWork(), generation); // still displayed as one second
  timing.current = 1600;
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  timing.current = 2600;
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_EQ(work.SnapshotGuiWork(), generation); // one-shot observation consumed

  EXPECT_FLOAT_EQ(cache.GetPlayPercentage(true), 26.0f);
  timing.current = 2601;
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  timing.current = 2700;
  auto stale = timing;
  stale.timelineGeneration = 1;
  EXPECT_FALSE(cache.SetPlayTimes(stale));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  ASSERT_EQ(cache.AcquireGuiCacheProgress(), 47.0f);
  timing.cacheOffsetPercentage = 20.1f;
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  timing.cacheOffsetPercentage = 21.0f;
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  ASSERT_EQ(cache.AcquireGuiCacheProgress(), 48.0f);
  timing.cacheOffsetPercentage.reset();
  ASSERT_TRUE(cache.SetPlayTimes(timing));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(cache.AcquireGuiCacheProgress());

  generation = work.SnapshotGuiWork();
  EXPECT_EQ(cache.GetPlayTime(true), 2700);
  cache.Reset();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_EQ(cache.GetPlayTime(), 0);
  EXPECT_FALSE(cache.AcquireGuiCacheProgress());
}

TEST(TestGUIProcessingObservation, AbsentPvrPlaybackConditionsRetainProviderAuthority)
{
  using namespace KODI::GUILIB::GUIINFO;
  using KODI::GUILIB::GUIProcessingObservationScope;
  CGUIInfoManager info;
  const auto check = [&](const char* text, bool expected, bool complete)
  {
    SCOPED_TRACE(text);
    info.ResetCache();
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression);
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check("PVR.IsPlayingRecording", false, true);
  check("PVR.IsPlayingEpgTag", false, true);
  check("PVR.IsRecordingPlayingChannel", false, true);
  check("PVR.IsPlayingActiveRecording", false, true);
  check("Player.ChannelPreviewActive", false, true);
  check("[PVR.IsRecordingPlayingChannel+!Player.ChannelPreviewActive]|"
        "PVR.IsPlayingActiveRecording", false, true);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(info.GetLabel(PVR_EPG_EVENT_FINISH_TIME, WINDOW_ID).empty());
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int, const CGUIInfo&,
                  std::string*) const override { return false; }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool& value, const CGUIListItem*, int, const CGUIInfo& query) const override
    {
      if (query.GetInfo() != PVR_IS_PLAYING_RECORDING)
        return false;
      value = true;
      return true;
    }
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  check("PVR.IsPlayingRecording", true, false);
  check("PVR.IsPlayingEpgTag", false, false);
  check("Player.ChannelPreviewActive", false, false);
  providers.UnregisterProvider(&foreign);
  check("PVR.IsPlayingRecording", false, true);
}

TEST(TestGUIProcessingObservation, SystemClockLabelObservesWallClockDeadline)
{
  using namespace KODI::GUILIB::GUIINFO;
  using KODI::GUILIB::GUIProcessingObservationScope;
  CGUIInfoManager info;
  const auto before = std::chrono::steady_clock::now();
  GUIProcessingObservationScope scope(std::nullopt, true);
  std::string value;
  CFileItem item;
  EXPECT_TRUE(info.GetInfoProviders().GetLabel(value, &item, WINDOW_ID,
                                               CGUIInfo(SYSTEM_TIME, TIME_FORMAT_SS), nullptr));
  EXPECT_FALSE(value.empty());
  const auto observed = scope.GetObservation();
  EXPECT_TRUE(observed.informationDependenciesComplete);
  ASSERT_TRUE(observed.earliestDeadline);
  EXPECT_GE(*observed.earliestDeadline, before);
  EXPECT_LE(*observed.earliestDeadline, std::chrono::steady_clock::now() + std::chrono::seconds(1));

  const auto dateBefore = std::chrono::steady_clock::now();
  GUIProcessingObservationScope dateScope(std::nullopt, true);
  EXPECT_TRUE(info.GetInfoProviders().GetLabel(value, &item, WINDOW_ID,
                                               CGUIInfo(SYSTEM_DATE), nullptr));
  const auto dateObservation = dateScope.GetObservation();
  EXPECT_TRUE(dateObservation.informationDependenciesComplete);
  ASSERT_TRUE(dateObservation.earliestDeadline);
  EXPECT_GE(*dateObservation.earliestDeadline, dateBefore);
  EXPECT_LE(*dateObservation.earliestDeadline,
            std::chrono::steady_clock::now() + std::chrono::hours(24));
}

TEST(TestGUIProcessingObservation, StackDurationPublishesOnlyEffectiveChanges)
{
  using namespace std::chrono_literals;
  CScopedImageWakePort port;
  CApplicationStackHelper stack;
  auto& work = port.current->WorkAvailable();

  auto generation = work.SnapshotGuiWork();
  stack.SetStackTotalTime(120s);
  EXPECT_EQ(stack.GetStackTotalTime(), 120s);
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  stack.SetStackTotalTime(120s);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  stack.SetStackTotalTime(0ms);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, DisplayObservationRequiresARegisteredWindowSystem)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CGUIInfoManager info;
  const CGUIInfo resolution(SYSTEM_SCREEN_RESOLUTION);
  auto& systemInfo = info.GetInfoProviders().GetSystemInfoProvider();

  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(systemInfo.ObserveDisplayInformation(resolution));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_TRUE(systemInfo.ObserveDisplayInformation(resolution));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  {
    GUIProcessingObservationScope scope;
    EXPECT_FALSE(systemInfo.ObserveDisplayInformation(resolution));
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  }
}

TEST(TestGUIProcessingObservation, PvrEventClockLabelsReceiveBoundedDeadlines)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CGUIInfoManager info;
  PVR::CPVRGUIInfo pvrInfo;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&pvrInfo);
  CFileItem item;

  const auto checkDeadline = [&](auto read)
  {
    const auto before = std::chrono::steady_clock::now();
    GUIProcessingObservationScope scope(std::nullopt, true);
    read();
    const auto observation = scope.GetObservation();
    EXPECT_TRUE(observation.informationDependenciesComplete);
    ASSERT_TRUE(observation.earliestDeadline);
    EXPECT_GE(*observation.earliestDeadline, before);
    EXPECT_LE(*observation.earliestDeadline,
              std::chrono::steady_clock::now() + std::chrono::seconds(1));
  };

  checkDeadline([&]
  {
    std::string value;
    ASSERT_TRUE(providers.GetLabel(value, &item, WINDOW_ID,
                                   CGUIInfo(PVR_EPG_EVENT_ELAPSED_TIME), nullptr));
  });
  checkDeadline([&]
  {
    int value{};
    ASSERT_TRUE(providers.GetInt(value, &item, WINDOW_ID, CGUIInfo(PVR_EPG_EVENT_PROGRESS)));
  });
  providers.UnregisterProvider(&pvrInfo);
}

TEST(TestGUIWindowTransition, PlayerInformationAndSeekBarOwnDeferredDialogProcessing)
{
  class NativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
  };

  CTestRunningDialog unknown(WINDOW_ID);
  CGUIDialogPlayerProcessInfo processInfo;

  EXPECT_FALSE(unknown.HasCompleteDeferredProcessingObservation());
  EXPECT_TRUE(processInfo.HasCompleteDeferredProcessingObservation());
  EXPECT_FALSE(processInfo.NeedsFrameMoveDuringDeferredProcessing());

  CTestWinSystem legacyWinSystem;
  CScopedWinSystemRegistration legacyRegistration(legacyWinSystem);
  CGUIDialogSeekBar legacySeekBar;
  EXPECT_FALSE(legacySeekBar.HasCompleteDeferredProcessingObservation());
  EXPECT_TRUE(legacySeekBar.NeedsFrameMoveDuringDeferredProcessing());

  NativeWinSystem nativeWinSystem;
  CScopedWinSystemRegistration nativeRegistration(nativeWinSystem);
  CGUIDialogSeekBar seekBar;
  EXPECT_FALSE(seekBar.NeedsFrameMoveDuringDeferredProcessing());
  EXPECT_TRUE(seekBar.HasCompleteDeferredProcessingObservation());
}

TEST(TestGUIWindowTransition, NativeStationaryPointerQualifiesRetainedFullscreen)
{
  class CNativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
  };
  class CSettledPointer : public CGUIWindowPointer
  {
  public:
    void SetSettled(bool settled)
    {
      CGUIWindow::m_active = true;
      m_wasRunning = settled;
      m_hasProcessed = true;
      m_bInvalidated = false;
    }
    void SetRunning(bool running) { CGUIWindow::m_active = running; }
  };

  CNativeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto* fullscreen = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  auto* pointer = new CSettledPointer;
  ASSERT_TRUE(manager.Add(fullscreen));
  ASSERT_TRUE(manager.Add(pointer));
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  CDirtyRegionList dirtyRegions;
  fullscreen->DoProcess(1, dirtyRegions);
  ASSERT_TRUE(fullscreen->HasProcessed());
  pointer->SetSettled(false);
  manager.RegisterDialog(pointer);
  EXPECT_FALSE(manager.HasStableVideoOsd(true));
  pointer->SetSettled(true);
  EXPECT_TRUE(pointer->HasCompleteDeferredProcessingObservation())
      << "NATIVE_POINTER_MUST_OWN_VISIBILITY_OBSERVATION";
  EXPECT_TRUE(manager.HasStableVideoOsd(true))
      << "STATIONARY_POINTER_MUST_ALLOW_NATIVE_RETENTION";
  EXPECT_FALSE(manager.HasStableVideoOsd()); // not an ordinary video OSD
  {
    CTestWinSystem legacy;
    CScopedWinSystemRegistration legacyRegistration(legacy);
    EXPECT_FALSE(pointer->HasCompleteDeferredProcessingObservation());
    EXPECT_FALSE(manager.HasStableVideoOsd(true));
  }
  // Desktop GL keeps the ordinary pointer traversal, so it can retain the
  // completed composition without claiming notification-driven processing.
  class CCompatibilityGlWinSystem : public CTestWinSystem
  {
  public:
    CCompatibilityGlWinSystem()
    {
      static_cast<CTestRenderSystem*>(GetRenderSystem())->backend = RenderBackend::OPENGL;
    }
    const std::string GetName() override { return "wayland"; }
    bool CanRetainGuiForVideo() const override { return qualified; }
    bool qualified{true};
  };
  {
    CCompatibilityGlWinSystem gl;
    CScopedWinSystemRegistration glRegistration(gl);
    EXPECT_FALSE(pointer->HasCompleteDeferredProcessingObservation());
    EXPECT_TRUE(manager.HasStableVideoOsd(true));
    EXPECT_TRUE(manager.CanObserveRetainedVideoComposition(false));
    EXPECT_FALSE(manager.HasStableVideoOsd());
    EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
    pointer->SetSettled(false);
    EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(false));
    pointer->SetSettled(true);
    pointer->SetInvalid();
    EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(true));
    pointer->SetSettled(true);
    gl.qualified = false;
    EXPECT_FALSE(manager.CanObserveRetainedVideoComposition(false));
  }
  pointer->SetRunning(false);
  manager.RemoveDialog(WINDOW_DIALOG_POINTER);
  manager.Remove(WINDOW_DIALOG_POINTER);
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
}

TEST(TestGUIProcessingObservation, NativePointerDeadlineIsExactAndRenewalPreservesAuthority)
{
  class CNativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
  };
  using Clock = CMouseStat::ActiveClock;
  CScopedImageWakePort port;
  CNativeWinSystem winSystem;
  CScopedWinSystemRegistration registration(winSystem);
  CMouseStat mouse;
  auto& work = port.current->WorkAvailable();
  mouse.SetActive(false);
  EXPECT_FALSE(mouse.GetActiveDeadline());
  const auto before = Clock::now();
  mouse.SetEnabled(true);
  const auto deadline = mouse.GetActiveDeadline();
  ASSERT_TRUE(deadline);
  EXPECT_GE(*deadline, before + std::chrono::milliseconds(MOUSE_ACTIVE_LENGTH));
  EXPECT_LE(*deadline, Clock::now() + std::chrono::milliseconds(MOUSE_ACTIVE_LENGTH));
  auto generation = work.SnapshotGuiWork();
  EXPECT_TRUE(mouse.IsActive(*deadline - Clock::duration{1}));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  mouse.SetState(MOUSE_STATE_FOCUS);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  mouse.SetState(MOUSE_STATE_FOCUS);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  mouse.SetActive(true);
  const auto renewed = mouse.GetActiveDeadline();
  ASSERT_TRUE(renewed);
  EXPECT_GE(*renewed, *deadline);
  EXPECT_TRUE(mouse.IsActive(*renewed - Clock::duration{1}));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(mouse.IsActive(*renewed));
  EXPECT_FALSE(mouse.GetActiveDeadline());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  EXPECT_FALSE(mouse.IsActive(*renewed));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  mouse.SetEnabled(true);
  EXPECT_TRUE(mouse.GetActiveDeadline());
  mouse.SetEnabled(false);
  EXPECT_FALSE(mouse.GetActiveDeadline());
  EXPECT_FALSE(mouse.IsActive());
}

TEST(TestGUIProcessingObservation, NativePointerVisibilityPublishesDeadlineIntoTraversal)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  class CNativeWinSystem : public CTestWinSystem
  {
  public:
    bool UsesNativeOwnerMediaExecution() const noexcept override { return true; }
  };
  class CPointer : public CGUIWindowPointer
  {
  public:
    using CGUIWindowPointer::UpdateVisibility;
  };
  class CInputServices : public CServiceManager
  {
  public:
    CInputServices() { m_inputManager = std::make_unique<CInputManager>(); }
  };
  struct CScopedInputServices
  {
    CScopedInputServices() : previous(std::move(g_application.m_ServiceManager))
    {
      g_application.m_ServiceManager = std::make_unique<CInputServices>();
    }
    ~CScopedInputServices()
    {
      g_application.m_ServiceManager.reset();
      g_application.m_ServiceManager = std::move(previous);
    }
    std::unique_ptr<CServiceManager> previous;
  };

  CNativeWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedGUIRegistration guiRegistration;
  CTestGUIComponent gui;
  CScopedInputServices services;
  auto& input = CServiceBroker::GetInputManager();
  CPointer pointer;
  input.SetMouseEnabled(true);
  const auto deadline = input.GetMouseActiveDeadline();
  ASSERT_TRUE(deadline);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    pointer.UpdateVisibility();
    const auto observation = scope.GetObservation();
    EXPECT_EQ(observation.earliestDeadline, deadline);
    EXPECT_TRUE(observation.informationDependenciesComplete);
    EXPECT_FALSE(observation.requiresCadence);
    EXPECT_EQ(KODI::APPLICATION::FullscreenGuiMaintenanceDeadline(
                  observation, CMouseStat::ActiveClock::now()), deadline);
  }
  input.SetMouseActive(false);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    pointer.UpdateVisibility();
    EXPECT_FALSE(scope.GetObservation().earliestDeadline);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
}

namespace
{
class FacetQueryDialog : public CGUIDialogMediaFilter
{
public:
  using CGUIDialogMediaFilter::GetFacetOptions;
  using CGUIDialogMediaFilter::GetItems;
  bool success{true};
  std::vector<CFileItemPtr> results;

protected:
  bool QueryFacetItems(const Filter&, CFileItemList& items, bool) override
  {
    for (const auto& item : results)
      items.Add(item);
    return success;
  }
};
} // namespace

TEST(TestGUIMediaWindow, FacetQueryFailureDiscardsPartialOptions)
{
  FacetQueryDialog dialog;
  CGUIDialogMediaFilter::Filter filter{};
  dialog.results.emplace_back(std::make_shared<CFileItem>("partial"));
  dialog.success = false;
  std::vector<std::string> options{"accepted"};
  EXPECT_EQ(-1, dialog.GetItems(filter, options));
  EXPECT_EQ((std::vector<std::string>{"accepted"}), options);
}

TEST(TestGUIMediaWindow, FacetQuerySuccessfulEmptyReplacesOptions)
{
  FacetQueryDialog dialog;
  CGUIDialogMediaFilter::Filter filter{};
  std::vector<std::string> options{"accepted"};
  EXPECT_EQ(0, dialog.GetItems(filter, options));
  EXPECT_TRUE(options.empty());
}

TEST(TestGUIMediaWindow, FacetQueryCountFailureIsNotZero)
{
  FacetQueryDialog dialog;
  CGUIDialogMediaFilter::Filter filter{};
  auto item = std::make_shared<CFileItem>();
  item->SetProperty("total", 0);
  dialog.results.emplace_back(item);
  std::vector<std::string> options;
  dialog.success = false;
  EXPECT_EQ(-1, dialog.GetItems(filter, options, true));
  dialog.success = true;
  EXPECT_EQ(0, dialog.GetItems(filter, options, true));
  item->SetProperty("total", 7);
  EXPECT_EQ(7, dialog.GetItems(filter, options, true));
}

TEST(TestGUIMediaWindow, FacetQueryRejectsMalformedCounts)
{
  FacetQueryDialog dialog;
  CGUIDialogMediaFilter::Filter filter{};
  auto item = std::make_shared<CFileItem>();
  dialog.results.emplace_back(item);
  std::vector<std::string> options;
  EXPECT_EQ(-1, dialog.GetItems(filter, options, true));
  item->SetProperty("total", -1);
  EXPECT_EQ(-1, dialog.GetItems(filter, options, true));
  item->SetProperty("total", "not a count");
  EXPECT_EQ(-1, dialog.GetItems(filter, options, true));
  item->SetProperty("total", static_cast<uint64_t>(1) << 40);
  EXPECT_EQ(-1, dialog.GetItems(filter, options, true));
  dialog.results.emplace_back(std::make_shared<CFileItem>());
  EXPECT_EQ(-1, dialog.GetItems(filter, options, true));
}

TEST(TestGUIMediaWindow, FacetQueryFailureRetainsAcceptedOptionsUntilEmptySuccess)
{
  FacetQueryDialog dialog;
  CGUIDialogMediaFilter::Filter filter{};
  dialog.results.emplace_back(std::make_shared<CFileItem>("accepted"));
  dialog.results.back()->SetLabel("accepted");
  std::vector<std::string> options;
  dialog.GetFacetOptions(filter, options);
  ASSERT_EQ((std::vector<std::string>{"accepted"}), options);
  dialog.results.clear();
  dialog.results.emplace_back(std::make_shared<CFileItem>("partial"));
  dialog.success = false;
  dialog.GetFacetOptions(filter, options);
  EXPECT_EQ((std::vector<std::string>{"accepted"}), options);
  dialog.results.clear();
  dialog.success = true;
  dialog.GetFacetOptions(filter, options);
  EXPECT_TRUE(options.empty());
}

TEST(TestGUIMediaWindow, FacetQueryInitialFailureRetainsSelectedRuleValues)
{
  FacetQueryDialog dialog;
  CGUIDialogMediaFilter::Filter filter{};
  KODI::PLAYLIST::CSmartPlaylistRule rule;
  rule.m_parameter = {"selected"};
  filter.rule = &rule;
  dialog.success = false;
  std::vector<std::string> options;
  dialog.GetFacetOptions(filter, options);
  EXPECT_EQ((std::vector<std::string>{"selected"}), options);
  EXPECT_EQ((std::vector<std::string>{"selected"}), rule.m_parameter);
  EXPECT_TRUE(filter.facetOptions.empty());
}

namespace
{
int RegisterTestSkinVariable(CGUIInfoManager& manager, const char* xmlText, int context = 0)
{
  CXBMCTinyXML xml;
  if (!xml.Parse(std::string{xmlText}) || !xml.RootElement())
    return 0;
  return manager.RegisterSkinVariableString(
      INFO::CSkinVariable::CreateFromXML(*xml.RootElement(), context));
}

class CTestSkinVariableProvider : public KODI::GUILIB::GUIINFO::CGUIInfoProvider
{
public:
  std::function<void()> onRead;
  bool InitCurrentItem(CFileItem*) override { return false; }
  bool GetLabel(std::string& value,
                const CFileItem*,
                int context,
                const KODI::GUILIB::GUIINFO::CGUIInfo& info,
                std::string*) const override
  {
    if (info.GetInfo() != PVR_CHANNEL_NUMBER_INPUT)
      return false;
    if (onRead)
      onRead();
    value = std::to_string(context);
    return true;
  }
  bool GetInt(int&, const CGUIListItem*, int,
              const KODI::GUILIB::GUIINFO::CGUIInfo&) const override { return false; }
  bool GetBool(bool&, const CGUIListItem*, int,
               const KODI::GUILIB::GUIINFO::CGUIInfo&) const override { return false; }
};
} // namespace

TEST(TestSkinVariableEvaluation, FreshItemLabelsMatchOrdinaryLabelSemantics)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetInfoManager();
  const char* expression = R"(prefix$INFO[ListItem.Label,$LBRACKET,$RBRACKET]$ESCINFO[ListItem.Label2]suffix)";
  const auto id = RegisterTestSkinVariable(manager,
      R"(<variable name="FreshItem"><value>prefix$INFO[ListItem.Label,$LBRACKET,$RBRACKET]$ESCINFO[ListItem.Label2]suffix</value></variable>)");
  ASSERT_GT(id, 0);
  CFileItem first;
  first.SetLabel("first");
  first.SetLabel2("quote\" and slash\\");
  CFileItem second;
  second.SetLabel("second");
  for (const auto* item : {&first, &second, &first})
  {
    for (bool preferImage : {false, true})
    {
      KODI::GUILIB::GUIINFO::CGUIInfoLabel reference(expression);
      const auto expected = reference.GetItemLabel(item, preferImage);
      EXPECT_EQ(preferImage ? manager.GetItemImage(item, 0, id)
                            : manager.GetItemLabel(item, 0, id), expected);
    }
  }
  EXPECT_EQ(manager.GetItemLabel(&second, 0, id), "prefix[second]suffix");
}

TEST(TestSkinVariableEvaluation, NestedConditionalVariablesRemainIndependent)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetInfoManager();
  ASSERT_GT(RegisterTestSkinVariable(manager,
      R"(<variable name="Inner"><value condition="ListItem.IsFolder">folder:$INFO[ListItem.Label]</value><value>file:$INFO[ListItem.Label]</value></variable>)"), 0);
  const auto outer = RegisterTestSkinVariable(manager,
      R"(<variable name="Outer"><value>$VAR[Inner] / $VAR[Inner]</value></variable>)");
  ASSERT_GT(outer, 0);
  EXPECT_EQ(manager.TranslateSkinVariableString("oUTER", 0), outer);
  CFileItem folder;
  folder.SetFolder(true);
  folder.SetLabel("A");
  CFileItem file;
  file.SetFolder(false);
  file.SetLabel("B");
  manager.ResetCache();
  EXPECT_EQ(manager.GetItemLabel(&folder, 0, outer), "folder:A / folder:A");
  EXPECT_EQ(manager.GetItemLabel(&file, 0, outer), "file:B / file:B");
  EXPECT_EQ(manager.GetItemLabel(&folder, 0, outer), "folder:A / folder:A");
}

TEST(TestSkinVariableEvaluation, ContextAndRegistryLifetimeArePreserved)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetInfoManager();
  CTestSkinVariableProvider provider;
  auto& providers = manager.GetInfoProviders();
  providers.RegisterProvider(&provider, false);
  struct Cleanup
  {
    CGUIInfoManager& manager;
    CTestSkinVariableProvider& provider;
    ~Cleanup() { manager.GetInfoProviders().UnregisterProvider(&provider); }
  } cleanup{manager, provider};
  const auto dynamic = RegisterTestSkinVariable(manager,
      R"(<variable name="Context"><value>$INFO[PVR.ChannelNumberInput]</value></variable>)");
  const auto fixed = RegisterTestSkinVariable(manager,
      R"(<variable name="Context"><value>$INFO[PVR.ChannelNumberInput]</value></variable>)", 5000);
  ASSERT_GT(dynamic, 0);
  ASSERT_GT(fixed, 0);
  ASSERT_NE(dynamic, fixed);
  EXPECT_EQ(manager.GetLabel(dynamic, 6000), "6000");
  EXPECT_EQ(manager.GetImage(dynamic, 7000), "7000");
  EXPECT_EQ(manager.GetLabel(fixed, 6000), "5000");
  int replacement = 0;
  provider.onRead = [&]
  {
    manager.Clear();
    replacement = RegisterTestSkinVariable(manager,
        R"(<variable name="Replacement"><value>new value</value></variable>)");
  };
  // Clearing the registry during provider evaluation must not destroy the
  // definition that owns the in-flight label. Reused ID is a new lookup.
  EXPECT_EQ(manager.GetLabel(dynamic, 8000), "8000");
  provider.onRead = {};
  EXPECT_EQ(replacement, dynamic);
  EXPECT_EQ(manager.GetLabel(replacement, 8000), "new value");
  EXPECT_TRUE(manager.GetLabel(fixed, 8000).empty());
}

TEST(TestSkinVariableEvaluation, EmptyMappedAndNonFileItemValuesMatchFreshLabels)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CTestGUIComponent gui;
  auto& manager = gui.GetInfoManager();
  const auto mapped = RegisterTestSkinVariable(manager,
      R"(<variable name="Mapped"><value>a$MAP[MissingMap,ListItem.Label,(,)]b</value></variable>)");
  ASSERT_GT(mapped, 0);
  CFileItem item;
  item.SetLabel("not empty");
  KODI::GUILIB::GUIINFO::CGUIInfoLabel reference("a$MAP[MissingMap,ListItem.Label,(,)]b");
  EXPECT_EQ(manager.GetItemLabel(&item, 0, mapped), reference.GetItemLabel(&item));
  EXPECT_EQ(manager.GetItemLabel(&item, 0, mapped), "ab");
  CXBMCTinyXML xml;
  ASSERT_TRUE(xml.Parse(std::string{R"(<variable name="Literal"><value>constant</value></variable>)"}));
  ASSERT_NE(xml.RootElement(), nullptr);
  std::unique_ptr<const INFO::CSkinVariableString> literal(
      INFO::CSkinVariable::CreateFromXML(*xml.RootElement(), 0));
  ASSERT_TRUE(literal);
  CGUIListItem nonFile;
  EXPECT_EQ(literal->GetValue(0), "constant");
  EXPECT_TRUE(literal->GetValue(0, false, &nonFile).empty());
  EXPECT_EQ(literal->GetValue(0, false, &item), "constant");
}

namespace
{
class RangeQueryDialog : public CGUIDialogMediaFilter
{
public:
  using CGUIDialogMediaFilter::GetRange;
  using CGUIDialogMediaFilter::ReadPreparedIntegerRange;
  using CGUIDialogMediaFilter::IntegerRanges;
  using CGUIDialogMediaFilter::IsDynamicRange;
  bool GetRange(const Filter& filter, int& min, int& interval, int& max)
  {
    return ResolveIntegerRange(m_mediaType, filter.field, min, interval, max,
      [this](const std::string&, const std::string&, int& low, int& high,
             const CDatabase::Filter&)
      {
        ++queries;
        low = lower;
        high = upper;
        return success;
      });
  }
  void SetMediaType(const std::string& type) { m_mediaType = type; }
  bool success{true};
  int lower{1};
  int upper{12};
  int queries{0};

};
} // namespace

TEST(TestGUIMediaWindow, RangeQueryFailureDoesNotChangeBoundsOrInterval)
{
  RangeQueryDialog dialog;
  dialog.SetMediaType("songs");
  dialog.success = false;
  CGUIDialogMediaFilter::Filter filter{};
  filter.field = Field::TIME;
  int lower = 101, step = 102, upper = 103;
  EXPECT_FALSE(dialog.GetRange(filter, lower, step, upper));
  EXPECT_EQ(101, lower);
  EXPECT_EQ(102, step);
  EXPECT_EQ(103, upper);
  EXPECT_EQ(1, dialog.queries);
}

TEST(TestGUIMediaWindow, RangeQuerySuccessPreservesFieldSpecificInterval)
{
  RangeQueryDialog dialog;
  dialog.SetMediaType("episodes");
  CGUIDialogMediaFilter::Filter filter{};
  filter.field = Field::AIR_DATE;
  int lower = 0, step = 0, upper = 0;
  ASSERT_TRUE(dialog.GetRange(filter, lower, step, upper));
  EXPECT_EQ(1, lower);
  EXPECT_EQ(60 * 60 * 24 * 7, step);
  EXPECT_EQ(12, upper);
  EXPECT_EQ(1, dialog.queries);
  dialog.SetMediaType("songs");
  filter.field = Field::TIME;
  ASSERT_TRUE(dialog.GetRange(filter, lower, step, upper));
  EXPECT_EQ(10, step);
  filter.field = Field::PLAYCOUNT;
  ASSERT_TRUE(dialog.GetRange(filter, lower, step, upper));
  EXPECT_EQ(1, step);
  dialog.lower = 0;
  dialog.upper = 0;
  ASSERT_TRUE(dialog.GetRange(filter, lower, step, upper));
  EXPECT_EQ(0, lower);
  EXPECT_EQ(0, upper);
  EXPECT_EQ(4, dialog.queries);
}

TEST(TestGUIMediaWindow, RangeQueryStaticRatingsDoNotAcquireDatabase)
{
  RangeQueryDialog dialog;
  dialog.SetMediaType("movies");
  dialog.success = false;
  CGUIDialogMediaFilter::Filter filter{};
  filter.field = Field::USER_RATING;
  int lower = 1, step = 2, upper = 3;
  ASSERT_TRUE(dialog.GetRange(filter, lower, step, upper));
  EXPECT_EQ(0, lower);
  EXPECT_EQ(1, step);
  EXPECT_EQ(10, upper);
  filter.field = Field::RATING;
  float low = 1, interval = 2, high = 3;
  ASSERT_TRUE(dialog.GetRange(filter, low, interval, high));
  EXPECT_FLOAT_EQ(0.0f, low);
  EXPECT_FLOAT_EQ(0.1f, interval);
  EXPECT_FLOAT_EQ(10.0f, high);
  EXPECT_EQ(0, dialog.queries);
}

TEST(TestGUIMediaWindow, RangeQueryRejectsInvertedBounds)
{
  RangeQueryDialog dialog;
  dialog.SetMediaType("songs");
  dialog.lower = 12;
  dialog.upper = 1;
  CGUIDialogMediaFilter::Filter filter{};
  filter.field = Field::PLAYCOUNT;
  int lower = 101, step = 102, upper = 103;
  EXPECT_FALSE(dialog.GetRange(filter, lower, step, upper));
  EXPECT_EQ(101, lower);
  EXPECT_EQ(102, step);
  EXPECT_EQ(103, upper);
}

namespace
{
class FacetCountPreparationDialog : public CGUIDialogMediaFilter
{
public:
  using CGUIDialogMediaFilter::FacetCountPreparation;
  using CGUIDialogMediaFilter::FacetCountRequest;
  using CGUIDialogMediaFilter::ReadFacetCount;

  static std::shared_ptr<FacetCountRequest> Request(const std::string& draft)
  {
    auto request = std::make_shared<FacetCountRequest>();
    request->token = std::make_shared<CFileItem>();
    request->draft = draft;
    request->path = "videodb://movies/titles/";
    request->mediaType = "movies";
    request->fields.emplace("genre", Field::GENRE);
    return request;
  }
};
} // namespace

TEST(TestGUIMediaWindow, FacetCountPreparationAdmitsOneBatch)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto first = FacetCountPreparationDialog::Request("first");
  state.Submit(first);
  EXPECT_EQ(first, state.Start());
  EXPECT_FALSE(state.Start());
  EXPECT_EQ(first, state.Complete(first->token));
  EXPECT_FALSE(state.Start());
  EXPECT_FALSE(state.Complete(first->token));
}

TEST(TestGUIMediaWindow, FacetCountPreparationCoalescesToNewestDraft)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto first = FacetCountPreparationDialog::Request("first");
  auto middle = FacetCountPreparationDialog::Request("middle");
  auto latest = FacetCountPreparationDialog::Request("latest");
  state.Submit(first);
  ASSERT_EQ(first, state.Start());
  state.Submit(middle);
  state.Submit(latest);
  EXPECT_TRUE(first->cancelled.load());
  EXPECT_TRUE(middle->cancelled.load());
  EXPECT_FALSE(latest->cancelled.load());
  EXPECT_FALSE(state.Start());
  EXPECT_FALSE(state.Complete(first->token));
  EXPECT_EQ(latest, state.Start());
  EXPECT_EQ(latest, state.Complete(latest->token));
}

TEST(TestGUIMediaWindow, FacetCountPreparationRejectsUnrelatedCompletion)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto first = FacetCountPreparationDialog::Request("first");
  auto unrelated = FacetCountPreparationDialog::Request("other");
  state.Submit(first);
  ASSERT_EQ(first, state.Start());
  EXPECT_FALSE(state.Complete(unrelated->token));
  EXPECT_FALSE(state.Complete({}));
  EXPECT_FALSE(state.Start());
  EXPECT_EQ(first, state.Complete(first->token));
}

TEST(TestGUIMediaWindow, FacetCountPreparationCloseRevokesPublication)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto first = FacetCountPreparationDialog::Request("first");
  state.Submit(first);
  ASSERT_EQ(first, state.Start());
  state.Invalidate();
  EXPECT_TRUE(first->cancelled.load());
  EXPECT_FALSE(state.Complete(first->token));
  EXPECT_FALSE(state.Start());
}

TEST(TestGUIMediaWindow, FacetCountPreparationReopenWaitsForRetirement)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto first = FacetCountPreparationDialog::Request("same");
  auto reopened = FacetCountPreparationDialog::Request("same");
  state.Submit(first);
  ASSERT_EQ(first, state.Start());
  state.Invalidate();
  EXPECT_FALSE(state.Matches(*reopened));
  state.Submit(reopened);
  EXPECT_FALSE(state.Start());
  EXPECT_FALSE(state.Complete(first->token));
  EXPECT_EQ(reopened, state.Start());
  EXPECT_EQ(reopened, state.Complete(reopened->token));
}

TEST(TestGUIMediaWindow, FacetCountPreparationMatchesOnlyExactSnapshot)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto first = FacetCountPreparationDialog::Request("first");
  auto same = FacetCountPreparationDialog::Request("first");
  state.Submit(first);
  EXPECT_TRUE(state.Matches(*same));
  same->path = "videodb://tvshows/titles/";
  EXPECT_FALSE(state.Matches(*same));
  same->path = first->path;
  same->fields.emplace("actor", Field::ACTOR);
  EXPECT_FALSE(state.Matches(*same));
  same->fields = first->fields;
  same->draft = "second";
  EXPECT_FALSE(state.Matches(*same));
}

TEST(TestGUIMediaWindow, FacetCountPreparationSubmissionFailureAllowsRetry)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto first = FacetCountPreparationDialog::Request("first");
  state.Submit(first);
  ASSERT_EQ(first, state.Start());
  // The owner retires an unqueued request without publishing any counts.
  ASSERT_EQ(first, state.Complete(first->token));
  EXPECT_TRUE(first->counts.empty());
  EXPECT_FALSE(state.Start());
  auto retry = FacetCountPreparationDialog::Request("first");
  state.Submit(retry);
  EXPECT_EQ(retry, state.Start());
}

TEST(TestGUIMediaWindow, FacetCountPreparationUsesSharedCountValidation)
{
  CFileItemList items;
  EXPECT_EQ(0, FacetCountPreparationDialog::ReadFacetCount(items, Field::GENRE));
  auto item = std::make_shared<CFileItem>();
  items.Add(item);
  EXPECT_EQ(-1, FacetCountPreparationDialog::ReadFacetCount(items, Field::GENRE));
  item->SetProperty("total", 13);
  EXPECT_EQ(13, FacetCountPreparationDialog::ReadFacetCount(items, Field::GENRE));
  item->SetProperty("total", -1);
  EXPECT_EQ(-1, FacetCountPreparationDialog::ReadFacetCount(items, Field::GENRE));
}

namespace
{
class FacetPickerPreparationDialog : public FacetCountPreparationDialog
{
public:
  using CGUIDialogMediaFilter::AcceptFacetPickerOptions;
  using CGUIDialogMediaFilter::GetStringListOptions;
  int queries{0};

  void SeedOptions(const std::vector<std::string>& values)
  {
    Filter filter{};
    filter.field = Field::GENRE;
    filter.facetOptions = values;
    m_filters["genre"] = std::move(filter);
  }

protected:
  bool QueryFacetItems(const Filter&, CFileItemList&, bool) override
  {
    ++queries;
    return false;
  }
};
} // namespace

TEST(TestGUIMediaWindow, FacetPickerPreparationMatchesExactControlAndFocus)
{
  FacetPickerPreparationDialog::FacetCountPreparation state;
  auto first = FacetPickerPreparationDialog::Request("draft");
  auto next = FacetPickerPreparationDialog::Request("draft");
  first->pickerControl = next->pickerControl = 50;
  first->focusControl = next->focusControl = 50;
  state.Submit(first);
  EXPECT_TRUE(state.Matches(*next));
  next->pickerControl = 51;
  EXPECT_FALSE(state.Matches(*next));
  next->pickerControl = 50;
  next->focusControl = 51;
  EXPECT_FALSE(state.Matches(*next));
}

TEST(TestGUIMediaWindow, FacetPickerPreparationSupersededResultCannotPublish)
{
  FacetPickerPreparationDialog::FacetCountPreparation state;
  auto first = FacetPickerPreparationDialog::Request("first");
  auto second = FacetPickerPreparationDialog::Request("second");
  state.Submit(first);
  ASSERT_EQ(first, state.Start());
  state.Submit(second);
  first->options.emplace("genre", std::vector<std::string>{"obsolete"});
  EXPECT_TRUE(first->cancelled.load());
  EXPECT_FALSE(state.Complete(first->token));
  EXPECT_EQ(second, state.Start());
  EXPECT_EQ(second, state.Complete(second->token));
}

TEST(TestGUIMediaWindow, FacetPickerPreparationFailureRetainsAcceptedOptions)
{
  CGUIDialogMediaFilter::Filter filter{};
  filter.field = Field::GENRE;
  filter.facetOptions = {"accepted"};
  auto request = FacetPickerPreparationDialog::Request("draft");
  EXPECT_FALSE(FacetPickerPreparationDialog::AcceptFacetPickerOptions(filter, *request, "genre"));
  EXPECT_EQ((std::vector<std::string>{"accepted"}), filter.facetOptions);
}

TEST(TestGUIMediaWindow, FacetPickerPreparationEmptySuccessReplacesAcceptedOptions)
{
  CGUIDialogMediaFilter::Filter filter{};
  filter.field = Field::GENRE;
  filter.facetOptions = {"accepted"};
  auto request = FacetPickerPreparationDialog::Request("draft");
  request->options.emplace("genre", std::vector<std::string>{});
  EXPECT_TRUE(FacetPickerPreparationDialog::AcceptFacetPickerOptions(filter, *request, "genre"));
  EXPECT_TRUE(filter.facetOptions.empty());
}

TEST(TestGUIMediaWindow, FacetPickerPreparationWrongFieldAndCancelledResultsRejected)
{
  CGUIDialogMediaFilter::Filter filter{};
  filter.field = Field::ACTOR;
  filter.facetOptions = {"accepted"};
  auto request = FacetPickerPreparationDialog::Request("draft");
  request->options.emplace("genre", std::vector<std::string>{"prepared"});
  EXPECT_FALSE(FacetPickerPreparationDialog::AcceptFacetPickerOptions(filter, *request, "genre"));
  filter.field = Field::GENRE;
  request->cancelled.store(true);
  EXPECT_FALSE(FacetPickerPreparationDialog::AcceptFacetPickerOptions(filter, *request, "genre"));
  EXPECT_EQ((std::vector<std::string>{"accepted"}), filter.facetOptions);
  request->cancelled.store(false);
  EXPECT_TRUE(FacetPickerPreparationDialog::AcceptFacetPickerOptions(filter, *request, "genre"));
  EXPECT_EQ((std::vector<std::string>{"prepared"}), filter.facetOptions);
}

TEST(TestGUIMediaWindow, FacetPickerPreparationOptionFillerDoesNotQueryDatabase)
{
  FacetPickerPreparationDialog dialog;
  auto setting = std::make_shared<CSettingString>("genre");
  std::vector<StringSettingOption> options;
  std::string current = "unchanged";
  dialog.SeedOptions({"accepted", "second"});
  dialog.GetStringListOptions(setting, options, current);
  ASSERT_EQ(2u, options.size());
  EXPECT_EQ("accepted", options[0].value);
  EXPECT_EQ("second", options[1].label);
  EXPECT_EQ("unchanged", current);
  EXPECT_EQ(0, dialog.queries);
  options.clear();
  dialog.SeedOptions({});
  dialog.GetStringListOptions(setting, options, current);
  EXPECT_TRUE(options.empty());
  EXPECT_EQ(0, dialog.queries);
}

TEST(TestGUIMediaWindow, FacetPickerPreparationDeferredOptionsAreExplicitOptIn)
{
  CSettingControlList ordinary;
  CSettingControlList deferred;
  EXPECT_FALSE(ordinary.HasDeferredOptions());
  deferred.SetDeferredOptions(true);
  EXPECT_TRUE(deferred.HasDeferredOptions());
  EXPECT_FALSE(ordinary.HasDeferredOptions());
}

TEST(TestGUIMediaWindow, FacetPickerPreparationRetirementPreservesNewDialogRequest)
{
  FacetPickerPreparationDialog::FacetCountPreparation state;
  auto oldRequest = FacetPickerPreparationDialog::Request("same");
  auto newRequest = FacetPickerPreparationDialog::Request("same");
  state.Submit(oldRequest);
  ASSERT_EQ(oldRequest, state.Start());
  state.Invalidate();
  state.Submit(newRequest);
  EXPECT_FALSE(state.Start());
  EXPECT_FALSE(state.Complete(oldRequest->token));
  ASSERT_EQ(newRequest, state.Start());
  EXPECT_EQ(newRequest, state.Complete(newRequest->token));
}

TEST(TestGUIMediaWindow, RangePreparationMissingResultCannotFabricateBounds)
{
  int low = 11, step = 12, high = 13;
  EXPECT_FALSE(RangeQueryDialog::ReadPreparedIntegerRange("songs", Field::TIME, {},
                                                          low, step, high));
  EXPECT_EQ(11, low);
  EXPECT_EQ(12, step);
  EXPECT_EQ(13, high);
}

TEST(TestGUIMediaWindow, RangePreparationReadsOnlyAcceptedField)
{
  const RangeQueryDialog::IntegerRanges ranges{{Field::TIME, {10, 10, 100}}};
  int low = 0, step = 0, high = 0;
  ASSERT_TRUE(RangeQueryDialog::ReadPreparedIntegerRange("songs", Field::TIME, ranges,
                                                         low, step, high));
  EXPECT_EQ(10, low);
  EXPECT_EQ(10, step);
  EXPECT_EQ(100, high);
  EXPECT_FALSE(RangeQueryDialog::ReadPreparedIntegerRange("songs", Field::PLAYCOUNT, ranges,
                                                          low, step, high));
  EXPECT_EQ(100, high);
}

TEST(TestGUIMediaWindow, RangePreparationRejectsInvalidPreparedBounds)
{
  const RangeQueryDialog::IntegerRanges ranges{{Field::TIME, {100, 10, 10}},
                                               {Field::YEAR, {1980, 0, 2026}}};
  int low = 11, step = 12, high = 13;
  EXPECT_FALSE(RangeQueryDialog::ReadPreparedIntegerRange("songs", Field::TIME, ranges,
                                                          low, step, high));
  EXPECT_FALSE(RangeQueryDialog::ReadPreparedIntegerRange("songs", Field::YEAR, ranges,
                                                          low, step, high));
  EXPECT_EQ(11, low);
  EXPECT_EQ(12, step);
  EXPECT_EQ(13, high);
}

TEST(TestGUIMediaWindow, RangePreparationStaticRatingNeedsNoPreparedResult)
{
  int low = 0, step = 0, high = 0;
  EXPECT_FALSE(RangeQueryDialog::IsDynamicRange(Field::USER_RATING));
  EXPECT_TRUE(RangeQueryDialog::IsDynamicRange(Field::YEAR));
  EXPECT_TRUE(RangeQueryDialog::IsDynamicRange(Field::AIR_DATE));
  EXPECT_TRUE(RangeQueryDialog::IsDynamicRange(Field::TIME));
  EXPECT_TRUE(RangeQueryDialog::IsDynamicRange(Field::PLAYCOUNT));
  ASSERT_TRUE(RangeQueryDialog::ReadPreparedIntegerRange("movies", Field::USER_RATING, {},
                                                         low, step, high));
  EXPECT_EQ(0, low);
  EXPECT_EQ(1, step);
  EXPECT_EQ(10, high);
}

TEST(TestGUIMediaWindow, RangePreparationSuccessfulEmptyIsNotFailure)
{
  const RangeQueryDialog::IntegerRanges ranges{{Field::YEAR, {0, 1, 0}}};
  int low = 11, step = 12, high = 13;
  ASSERT_TRUE(RangeQueryDialog::ReadPreparedIntegerRange("movies", Field::YEAR, ranges,
                                                         low, step, high));
  EXPECT_EQ(0, low);
  EXPECT_EQ(1, step);
  EXPECT_EQ(0, high);
}

TEST(TestGUIMediaWindow, RangePreparationSupersededOpenCannotPublish)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto old = FacetCountPreparationDialog::Request("old");
  auto latest = FacetCountPreparationDialog::Request("latest");
  state.Submit(old);
  ASSERT_EQ(old, state.Start());
  state.Submit(latest);
  EXPECT_TRUE(old->cancelled.load());
  EXPECT_FALSE(state.Start());
  EXPECT_FALSE(state.Complete(old->token));
  EXPECT_EQ(latest, state.Start());
  EXPECT_EQ(latest, state.Complete(latest->token));
}

TEST(TestGUIMediaWindow, RangePreparationRevocationRetainsWorkerSlotUntilCompletion)
{
  FacetCountPreparationDialog::FacetCountPreparation state;
  auto old = FacetCountPreparationDialog::Request("old");
  auto latest = FacetCountPreparationDialog::Request("new");
  state.Submit(old);
  ASSERT_EQ(old, state.Start());
  state.Invalidate();
  state.Submit(latest);
  EXPECT_FALSE(state.Start());
  EXPECT_FALSE(state.Complete(latest->token));
  EXPECT_FALSE(state.Complete(old->token));
  EXPECT_EQ(latest, state.Start());
  EXPECT_EQ(latest, state.Complete(latest->token));
}

TEST(TestGUIProcessingObservation, IndexedControlStateChangesInvalidateInFlightObservation)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& work = port.current->WorkAvailable();

  class CTestSemanticControl : public CGUIControl
  {
  public:
    CTestSemanticControl() : CGUIControl(WINDOW_ID, CHILD_ID, 0, 0, 10, 10) {}
    CGUIControl* Clone() const override { return new CTestSemanticControl(*this); }
    void FinishHideAnimation()
    {
      UpdateStates(ANIM_TYPE_HIDDEN, ANIM_PROCESS_NORMAL, ANIM_STATE_APPLIED);
    }
  };

  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* first = new CTestSemanticControl;
  auto* second = new CTestSemanticControl;
  window->AddControl(first);
  window->AddControl(second); // duplicate IDs must not hide a producer's membership

  GUIProcessingObservationScope scope(std::nullopt, true);
  auto generation = work.SnapshotGuiWork();
  second->SetFocus(true);
  EXPECT_TRUE(second->HasFocus());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  second->SetFocus(true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  second->SetVisible(false);
  EXPECT_FALSE(second->IsVisible());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  second->SetVisible(false);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  second->SetEnabled(false);
  EXPECT_TRUE(second->IsDisabled());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  second->SetEnabled(false);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  second->SetVisible(true, true);
  EXPECT_TRUE(second->IsVisible());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  second->FinishHideAnimation();
  EXPECT_FALSE(second->IsVisible());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  second->FinishHideAnimation();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  // A parent pointer alone is not membership (e.g. materialised layouts).
  CTestSemanticControl detached;
  detached.SetParentControl(window);
  generation = work.SnapshotGuiWork();
  detached.SetFocus(true);
  detached.SetVisible(false);
  detached.SetEnabled(false);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  detached.SetParentControl(nullptr);

  // Observation collection is not permission to suppress real producer work.
  generation = work.SnapshotGuiWork();
  first->SetFocus(true);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, IndexedGroupTopologyAndCachedFocusPublishSemanticChanges)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  GUIProcessingObservationScope scope(std::nullopt, true);
  auto generation = work.SnapshotGuiWork();
  auto* group = new CGUIControlGroup(WINDOW_ID, 0, 0, 0, 10, 10);
  window->AddControl(group);
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  auto* child = new CGUIControlGroup(WINDOW_ID, CHILD_ID, 0, 0, 10, 10);
  group->AddControl(child);
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  // A cached focus change can alter a query without changing a leaf flag.
  CGUIMessage select(GUI_MSG_ITEM_SELECT, WINDOW_ID, 0, CHILD_ID);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(group->OnMessage(select));
  EXPECT_EQ(CHILD_ID, group->GetFocusedControlID());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(group->OnMessage(select));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  CGUIMessage focused(GUI_MSG_FOCUSED, WINDOW_ID, CHILD_ID);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(window->OnMessage(focused));
  EXPECT_EQ(CHILD_ID, window->GetFocusedControlID());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  window->ResetControlStates();
  EXPECT_EQ(0, window->GetFocusedControlID());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(group->RemoveControl(child));
  delete child;
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  group->ClearAll(); // clear cached focus even when the group is empty
  EXPECT_EQ(0, group->GetFocusedControlID());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  group->ClearAll();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  CGUIControlGroup detached(WINDOW_ID, GROUP_ID, 0, 0, 10, 10);
  detached.SetParentControl(window);
  generation = work.SnapshotGuiWork();
  auto* detachedChild = new CGUIControlGroup(WINDOW_ID, CHILD_ID, 0, 0, 10, 10);
  detached.AddControl(detachedChild);
  CGUIMessage detachedSelect(GUI_MSG_ITEM_SELECT, WINDOW_ID, GROUP_ID, CHILD_ID);
  ASSERT_TRUE(detached.OnMessage(detachedSelect));
  detached.ClearAll();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  detached.SetParentControl(nullptr);
}

TEST(TestGUIProcessingObservation, IndexedControlPredicatesRequireExactPublishedProducer)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};
  auto* control = new CGUIControlGroup(WINDOW_ID, CHILD_ID, 0, 0, 10, 10);
  window->AddControl(control);
  auto visible = info.Register("Control.IsVisible(" + std::to_string(CHILD_ID) + ")", WINDOW_ID);
  auto enabled = info.Register("Control.IsEnabled(" + std::to_string(CHILD_ID) + ")", WINDOW_ID);
  ASSERT_TRUE(visible);
  ASSERT_TRUE(enabled);
  const auto check = [&](const auto& expression, bool expected, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(visible, true, true);
  check(enabled, true, true);
  auto generation = work.SnapshotGuiWork();
  control->SetVisible(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(visible, false, true);
  generation = work.SnapshotGuiWork();
  control->SetEnabled(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(enabled, false, true);
  control->SetVisible(true);
  control->SetEnabled(true);
  check(visible, true, true);
  check(enabled, true, true);

  // Duplicates may change which producer GetControl selects.
  auto* duplicate = new CGUIControlGroup(WINDOW_ID, CHILD_ID, 0, 0, 10, 10);
  window->AddControl(duplicate);
  check(visible, true, false);
  check(enabled, true, false);
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;
  check(visible, true, true);

  class ForeignProvider : public KODI::GUILIB::GUIINFO::CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string&, const CFileItem*, int,
                  const KODI::GUILIB::GUIINFO::CGUIInfo&, std::string*) const override
    { return false; }
    bool GetInt(int&, const CGUIListItem*, int,
                const KODI::GUILIB::GUIINFO::CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int,
                 const KODI::GUILIB::GUIINFO::CGUIInfo&) const override { return false; }
  } foreign;
  auto& providers = info.GetInfoProviders();
  providers.RegisterProvider(&foreign, false);
  check(visible, true, false);
  providers.UnregisterProvider(&foreign);
  check(visible, true, true);

  ASSERT_TRUE(window->RemoveControl(control));
  delete control;
  check(visible, false, false);
  class COpaqueControl : public CGUIControlGroup
  {
  public:
    COpaqueControl() : CGUIControlGroup(WINDOW_ID, CHILD_ID, 0, 0, 10, 10) {}
    bool IsVisible() const override { return true; }
  };
  window->AddControl(new COpaqueControl);
  check(visible, true, false);
  check(enabled, true, false);
}

TEST(TestGUIProcessingObservation, CachedWindowFocusDependencyRequiresPublishedIdentity)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  window->AddControl(new CGUIControlGroup(WINDOW_ID, CHILD_ID, 0, 0, 10, 10));
  window->AddControl(new CGUIControlGroup(WINDOW_ID, GROUP_ID, 0, 0, 10, 10));
  auto child = info.Register("Control.HasFocus(" + std::to_string(CHILD_ID) + ")", WINDOW_ID);
  auto group = info.Register("Control.HasFocus(" + std::to_string(GROUP_ID) + ")", WINDOW_ID);
  ASSERT_TRUE(child);
  ASSERT_TRUE(group);

  const auto check = [&](const auto& expression, bool expected, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  ASSERT_FALSE(window->HasPublishedCachedFocusID());
  check(child, false, false);

  CGUIMessage first(GUI_MSG_FOCUSED, WINDOW_ID, CHILD_ID);
  auto generation = work.SnapshotGuiWork();
  ASSERT_TRUE(window->OnMessage(first));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  ASSERT_TRUE(window->HasPublishedCachedFocusID());
  check(child, true, true);
  check(group, false, true);

  CGUIMessage second(GUI_MSG_FOCUSED, WINDOW_ID, GROUP_ID);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(window->OnMessage(second));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(child, false, true);
  check(group, true, true);

  generation = work.SnapshotGuiWork();
  window->ResetControlStates();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  ASSERT_FALSE(window->HasPublishedCachedFocusID());
  check(child, false, false);
  check(group, false, false);
}

TEST(TestGUIProcessingObservation, IndexedGroupSelectedChildDependencyUsesPublishedIdentity)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* group = new CGUIControlGroup(WINDOW_ID, GROUP_ID, 0, 0, 10, 10);
  window->AddControl(group);
  group->AddControl(new CGUIControlGroup(WINDOW_ID, CHILD_ID, 0, 0, 10, 10));
  const auto prefix = "ControlGroup(" + std::to_string(GROUP_ID) + ").HasFocus(";
  auto selected = info.Register(prefix + std::to_string(CHILD_ID) + ")", WINDOW_ID);
  auto recursive = info.Register(prefix + "0)", WINDOW_ID);
  ASSERT_TRUE(selected);
  ASSERT_TRUE(recursive);
  const auto check = [&](const auto& expression, bool expected, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(selected, false, true);
  check(recursive, false, true);

  CGUIMessage select(GUI_MSG_ITEM_SELECT, WINDOW_ID, GROUP_ID, CHILD_ID);
  auto generation = work.SnapshotGuiWork();
  ASSERT_TRUE(group->OnMessage(select));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(selected, true, true);
  // Cached selection does not imply actual focus in the qualified subtree.
  check(recursive, false, true);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(group->OnMessage(select));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  auto* duplicate = new CGUIControlGroup(WINDOW_ID, GROUP_ID, 0, 0, 10, 10);
  ASSERT_TRUE(duplicate->OnMessage(select));
  window->AddControl(duplicate);
  check(selected, true, false);
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;
  check(selected, true, true);

  CGUIMessage reset(GUI_MSG_ITEM_SELECT, WINDOW_ID, GROUP_ID, 0);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(group->OnMessage(reset));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(selected, false, true);
  ASSERT_TRUE(window->RemoveControl(group));
  delete group;
  check(selected, false, false);
}

TEST(TestGUIProcessingObservation, NativeControlConsumersUsePublishedState)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};
  auto* group = new CGUIControlGroup(WINDOW_ID, GROUP_ID, 0, 0, 100, 100);
  window->AddControl(group);
  auto* list = new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100,
                                     VERTICAL, CScroller(0), 0);
  group->AddControl(list);
  constexpr int labelId = 18900;
  auto* label = new CGUILabelControl(WINDOW_ID, labelId, 0, 0, 100, 100,
                                     CLabelInfo{}, false, false);
  group->AddControl(label);
  const auto check = [&](const std::string& text, bool expected, bool complete)
  {
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression);
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected) << text;
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete) << text;
  };
  const auto focus = "ControlGroup(" + std::to_string(GROUP_ID) + ").HasFocus(0)";
  const std::string empty = "String.IsEmpty(Control.GetLabel(18900))";
  check(focus, false, true);
  auto generation = work.SnapshotGuiWork();
  list->SetFocus(true);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(focus, true, true);
  list->SetFocus(false);
  check(focus, false, true);
  class COpaqueGroup : public CGUIControlGroup
  {
  public:
    COpaqueGroup() : CGUIControlGroup(WINDOW_ID, 5199, 0, 0, 10, 10) {}
  };
  auto* opaque = new COpaqueGroup;
  group->AddControl(opaque);
  check(focus, false, false);
  ASSERT_TRUE(group->RemoveControl(opaque));
  delete opaque;
  check(focus, false, true);
  check(empty, true, true);
  generation = work.SnapshotGuiWork();
  label->SetLabel("title");
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(empty, false, true);
  generation = work.SnapshotGuiWork();
  label->SetLabel("title");
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  label->SetInfo(CGUIInfoLabel(""));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(empty, true, true);
  label->SetInfo(CGUIInfoLabel("title", "fallback"));
  check(empty, false, false);
}

TEST(TestGUIProcessingObservation, IndexedContainerSelectionAndContentPublishSemanticChanges)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& work = port.current->WorkAvailable();

  class CTestContainer : public CGUIBaseContainer
  {
  public:
    explicit CTestContainer(int id)
      : CGUIBaseContainer(WINDOW_ID, id, 0, 0, 100, 100, VERTICAL, CScroller(0), 0)
    {
    }
    CTestContainer* Clone() const override { return new CTestContainer(*this); }
    void ChangeCursor(int cursor) { SetCursor(cursor); }
    void ChangeOffset(int offset) { SetOffset(offset); }
  };

  class CTestProvider : public IListProvider
  {
  public:
    CTestProvider() : IListProvider(WINDOW_ID) {}
    std::unique_ptr<IListProvider> Clone() override
    {
      return std::make_unique<CTestProvider>(*this);
    }
    bool Update(bool forceRefresh) override
    {
      metadataChanged = std::exchange(pendingMetadataChange, false);
      if (metadataChanged && item)
        item->SetProperty("id", CVariant("changed"));
      return std::exchange(changed, false) || forceRefresh;
    }
    bool ItemPropertiesChanged() const override { return metadataChanged; }
    void Fetch(std::vector<std::shared_ptr<CGUIListItem>>& items) override
    {
      ++fetches;
      item = std::make_shared<CFileItem>(label);
      items = {item};
    }
    bool OnClick(const std::shared_ptr<CGUIListItem>&) override { return false; }
    bool changed{true};
    bool pendingMetadataChange{false};
    bool metadataChanged{false};
    unsigned int fetches{0};
    std::shared_ptr<CFileItem> item;
    std::string label{"First"};
  };

  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* container = new CTestContainer(CHILD_ID);
  auto* provided = new CTestContainer(DEFAULT_CONTROL_ID);
  window->AddControl(container);
  window->AddControl(provided);
  GUIProcessingObservationScope scope(std::nullopt, true);

  auto generation = work.SnapshotGuiWork();
  container->ChangeCursor(1);
  EXPECT_EQ(1, container->GetSelectedItem());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  generation = work.SnapshotGuiWork();
  container->ChangeCursor(1);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  container->ChangeOffset(2);
  EXPECT_EQ(3, container->GetSelectedItem());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  container->ChangeOffset(2);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  container->ChangeCursor(0);
  container->ChangeOffset(0);

  CFileItemList first;
  first.Add(std::make_shared<CFileItem>("First"));
  CGUIMessage bind(GUI_MSG_LABEL_BIND, WINDOW_ID, CHILD_ID, 0, 0, &first);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(container->OnMessage(bind));
  EXPECT_EQ(1u, container->GetRows());
  EXPECT_EQ(0, container->GetSelectedItem());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  CFileItemList second;
  second.Add(std::make_shared<CFileItem>("Second"));
  CGUIMessage replace(GUI_MSG_LABEL_BIND, WINDOW_ID, CHILD_ID, 0, 0, &second);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(container->OnMessage(replace));
  EXPECT_EQ(1u, container->GetRows());
  EXPECT_EQ(0, container->GetSelectedItem());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  CGUIMessage reset(GUI_MSG_LABEL_RESET, WINDOW_ID, CHILD_ID);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(container->OnMessage(reset));
  EXPECT_EQ(0u, container->GetRows());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(container->OnMessage(reset));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  auto provider = std::make_unique<CTestProvider>();
  auto* providerState = provider.get();
  generation = work.SnapshotGuiWork();
  provided->SetListProvider(std::move(provider));
  EXPECT_EQ(1u, provided->GetRows());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  provided->UpdateListProvider();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  const auto originalItem = providerState->item;
  const auto fetches = providerState->fetches;
  providerState->pendingMetadataChange = true;
  provided->UpdateListProvider();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_EQ(providerState->fetches, fetches);
  EXPECT_EQ(providerState->item, originalItem);
  EXPECT_EQ(originalItem->GetProperty("id").asString(), "changed");
  EXPECT_EQ(0, provided->GetSelectedItem());
  generation = work.SnapshotGuiWork();
  provided->UpdateListProvider();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  providerState->label = "Replacement";
  providerState->changed = true;
  provided->UpdateListProvider();
  EXPECT_EQ(1u, provided->GetRows());
  EXPECT_EQ(0, provided->GetSelectedItem());
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  CTestContainer detached(CHILD_ID);
  detached.SetParentControl(window);
  generation = work.SnapshotGuiWork();
  detached.ChangeCursor(1);
  detached.ChangeOffset(2);
  ASSERT_TRUE(detached.OnMessage(bind));
  ASSERT_TRUE(detached.OnMessage(reset));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  detached.SetParentControl(nullptr);
}

TEST(TestGUIProcessingObservation, ImplicitIndexedWindowContextUsesPublishedLifecycle)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& providers = gui.GetInfoManager().GetInfoProviders();
  auto& work = port.current->WorkAvailable();

  constexpr int dialogId = WINDOW_DIALOG_SEEK_BAR;
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup()
    {
      manager.RemoveDialog(WINDOW_DIALOG_SEEK_BAR);
      for (int id : {WINDOW_DIALOG_SEEK_BAR, WINDOW_HOME, WINDOW_FULLSCREEN_VIDEO})
      {
        if (manager.GetWindow(id))
          manager.Remove(id);
      }
    }
  } cleanup{manager};

  auto* home = new CTestAnimatedWindow(WINDOW_HOME);
  auto* video = new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO);
  home->SetLoadType(CGUIWindow::KEEP_IN_MEMORY);
  video->SetLoadType(CGUIWindow::KEEP_IN_MEMORY);
  ASSERT_TRUE(manager.Add(home));
  ASSERT_TRUE(manager.Add(video));
  auto* homeControl = new CGUIControlGroup(WINDOW_HOME, CHILD_ID, 0, 0, 10, 10);
  auto* videoControl =
      new CGUIControlGroup(WINDOW_FULLSCREEN_VIDEO, CHILD_ID, 0, 0, 10, 10);
  home->AddControl(homeControl);
  video->AddControl(videoControl);
  videoControl->SetEnabled(false);

  const CGUIInfo query(CONTROL_IS_ENABLED, CHILD_ID);
  const auto check = [&](int context, bool expected, bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    bool value = !expected;
    ASSERT_TRUE(providers.GetBool(value, nullptr, context, query));
    EXPECT_EQ(value, expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  manager.ActivateWindow(WINDOW_HOME);
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_HOME);
  check(0, true, true);
  check(WINDOW_INVALID, true, true);
  auto generation = work.SnapshotGuiWork();
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  manager.AfterRender();
  manager.FrameMove();
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_FULLSCREEN_VIDEO);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  // Restore the intended semantic value after the real window transition.
  videoControl->SetEnabled(false);
  check(0, false, true);
  check(WINDOW_HOME, true, true);

  class CRouteDialog : public CGUIDialog
  {
  public:
    CRouteDialog() : CGUIDialog(WINDOW_DIALOG_SEEK_BAR, "", DialogModalityType::MODELESS) {}
    using CGUIDialog::SetDialogModality;
  };
  auto* dialog = new CRouteDialog;
  ASSERT_TRUE(manager.Add(dialog));
  dialog->AddControl(new CGUIControlGroup(dialogId, CHILD_ID, 0, 0, 10, 10));
  generation = work.SnapshotGuiWork();
  manager.RegisterDialog(dialog);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(0, false, true);
  generation = work.SnapshotGuiWork();
  dialog->SetDialogModality(DialogModalityType::MODAL);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(0, true, true);
  check(WINDOW_FULLSCREEN_VIDEO, false, true);
  generation = work.SnapshotGuiWork();
  dialog->SetDialogModality(DialogModalityType::MODELESS);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(0, false, true);
  dialog->SetDialogModality(DialogModalityType::MODAL);
  generation = work.SnapshotGuiWork();
  manager.RemoveDialog(dialogId);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(0, false, true);
  manager.Remove(dialogId);

  class CForeignDialog : public CGUIWindow
  {
  public:
    CForeignDialog() : CGUIWindow(WINDOW_DIALOG_SEEK_BAR, "") {}
    bool IsModalDialog() const override { return modal; }
    bool modal{false};
  };
  auto* foreign = new CForeignDialog;
  ASSERT_TRUE(manager.Add(foreign));
  foreign->AddControl(new CGUIControlGroup(dialogId, CHILD_ID, 0, 0, 10, 10));
  manager.RegisterDialog(foreign);
  check(0, false, false);
  foreign->modal = true;
  check(0, true, false);
  check(WINDOW_FULLSCREEN_VIDEO, false, true);
  manager.RemoveDialog(dialogId);
  manager.Remove(dialogId);
  check(0, false, true);

  generation = work.SnapshotGuiWork();
  manager.PreviousWindow();
  manager.AfterRender();
  manager.FrameMove();
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_HOME);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(0, true, true);

  // Cursor reads use the same unfiltered window route with their existing
  // concrete-container and indexed-identity admission requirements.
  home->AddControl(
      new CGUIListContainer(WINDOW_HOME, GROUP_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0));
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    bool value = false;
    ASSERT_TRUE(providers.GetBool(value, nullptr, 0, CGUIInfo(CONTAINER_POSITION, GROUP_ID, 0)));
    EXPECT_TRUE(value);
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
}

TEST(TestGUIProcessingObservation, IndexedContainerCursorDependencyRequiresPublishedIdentity)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& providers = gui.GetInfoManager().GetInfoProviders();
  auto& work = port.current->WorkAvailable();

  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* list =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(list);
  const CGUIInfo first(CONTAINER_POSITION, CHILD_ID, 0);
  const CGUIInfo second(CONTAINER_POSITION, CHILD_ID, 1);
  const CGUIInfo secondRow(CONTAINER_ROW, CHILD_ID, 1);
  const CGUIInfo otherColumn(CONTAINER_COLUMN, CHILD_ID, 9);
  const auto check = [&](const CGUIInfo& query, bool expected, bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    bool value = !expected;
    ASSERT_TRUE(providers.GetBool(value, nullptr, WINDOW_ID, query));
    EXPECT_EQ(value, expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto checkLabel = [&](const std::string& expected, bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    std::string value;
    ASSERT_TRUE(providers.GetLabel(value, nullptr, WINDOW_ID, first, nullptr));
    EXPECT_EQ(value, expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };

  check(first, true, true);
  check(second, false, true);
  check(secondRow, false, true);
  check(otherColumn, true, true);
  checkLabel("0", true);

  auto* duplicate =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(duplicate);
  check(first, true, false);
  checkLabel("0", false);
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;

  CFileItemList items;
  items.Add(std::make_shared<CFileItem>("First"));
  items.Add(std::make_shared<CFileItem>("Second"));
  CGUIMessage bind(GUI_MSG_LABEL_BIND, WINDOW_ID, CHILD_ID, 1, 0, &items);
  const auto generation = work.SnapshotGuiWork();
  ASSERT_TRUE(list->OnMessage(bind));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(first, false, true);
  check(second, true, true);
  check(secondRow, true, true);
  checkLabel("1", true);

  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    const auto& controlProvider = providers.GetGUIControlsInfoProvider();
    EXPECT_FALSE(controlProvider.CanObserveIndexedContainerCursor(0, first));
    EXPECT_FALSE(controlProvider.CanObserveIndexedContainerCursor(
        WINDOW_ID, CGUIInfo(CONTAINER_POSITION, 0, 1)));
    EXPECT_FALSE(controlProvider.CanObserveIndexedContainerCursor(
        WINDOW_ID, CGUIInfo(CONTAINER_SCROLLING, CHILD_ID)));
    EXPECT_FALSE(controlProvider.CanObserveIndexedContainerCursor(
        WINDOW_ID, CGUIInfo(CONTAINER_HAS_NEXT, CHILD_ID)));
  }
  ASSERT_TRUE(window->RemoveControl(list));
  delete list;

  class COpaqueList : public CGUIListContainer
  {
  public:
    COpaqueList()
      : CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0)
    {
    }
  };
  window->AddControl(new COpaqueList);
  check(first, true, false);
  checkLabel("0", false);
}

TEST(TestGUIProcessingObservation, IndexedContainerGeometryPublishesEffectiveChanges)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& providers = gui.GetInfoManager().GetInfoProviders();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  class CGeometryList : public CGUIListContainer
  {
  public:
    CGeometryList()
      : CGUIListContainer(WINDOW_ID, DEFAULT_CONTROL_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0)
    {
    }
    bool CalculateScreenRange() override
    {
      m_screenStart = 0.0f;
      m_screenEnd = screenEnd;
      m_hasScreenRange = true;
      return true;
    }
    void RefreshPageSize() { CalculatePageSize(false); }
    float screenEnd{100.0f};
  };
  auto* ordinary = new CGeometryList;
  window->AddControl(ordinary);
  CXBMCTinyXML ordinaryLayout;
  ASSERT_TRUE(ordinaryLayout.Parse(std::string{
      R"(<control><itemlayout width="20" height="20"/><focusedlayout width="20" height="20"/></control>)"}));
  ordinary->LoadLayout(ordinaryLayout.RootElement());
  ordinary->AllocResources();
  auto pageGeneration = work.SnapshotGuiWork();
  ordinary->screenEnd = 40.0f;
  ordinary->RefreshPageSize();
  EXPECT_GT(work.SnapshotGuiWork(), pageGeneration);
  pageGeneration = work.SnapshotGuiWork();
  ordinary->RefreshPageSize();
  EXPECT_EQ(work.SnapshotGuiWork(), pageGeneration);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(providers.GetGUIControlsInfoProvider().CanObserveIndexedContainerGeometry(
        WINDOW_ID, CGUIInfo(CONTAINER_NUM_PAGES, DEFAULT_CONTROL_ID), true));
  }

  auto* panel =
      new CGUIPanelContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(panel);
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="20" height="20"/><focusedlayout width="20" height="20"/></control>)"}));
  panel->LoadLayout(layout.RootElement());
  panel->AllocResources();
  CFileItemList items;
  for (int i = 0; i < 50; ++i)
    items.Add(std::make_shared<CFileItem>(std::to_string(i)));
  CGUIMessage bind(GUI_MSG_LABEL_BIND, WINDOW_ID, CHILD_ID, 3, 0, &items);
  ASSERT_TRUE(panel->OnMessage(bind));
  ASSERT_EQ(panel->GetSelectedItem(), 3);

  const auto label = [&](int id, const std::string& expected, bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    std::string value;
    ASSERT_TRUE(providers.GetLabel(value, nullptr, WINDOW_ID, CGUIInfo(id, CHILD_ID), nullptr));
    EXPECT_EQ(value, expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto condition = [&](int id, int data, bool expected, bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    bool value = !expected;
    ASSERT_TRUE(providers.GetBool(value, nullptr, WINDOW_ID, CGUIInfo(id, CHILD_ID, data)));
    EXPECT_EQ(value, expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  label(CONTAINER_NUM_PAGES, "2", true);
  label(CONTAINER_NUM_ALL_ITEMS, "50", true);
  label(CONTAINER_ROW, "0", true);
  condition(CONTAINER_COLUMN, 3, true, true);
  condition(CONTAINER_HAS_NEXT, 0, true, true);
  condition(CONTAINER_HAS_PREVIOUS, 0, false, true);
  condition(CONTAINER_SCROLLING, 0, false, true);
  label(CONTAINER_NUM_ITEMS, "50", false);
  // A mutable first-row parent predicate changes NumItems without changing
  // membership. Keep the nonempty route conservative in both states.
  items.Get(0)->SetLabel("..");
  label(CONTAINER_NUM_ITEMS, "49", false);
  label(CONTAINER_NUM_ALL_ITEMS, "50", true);

  // Recalculate with the same selection but a different column count.
  panel->SetWidth(40);
  auto generation = work.SnapshotGuiWork();
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    panel->AllocResources();
  }
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_EQ(panel->GetSelectedItem(), 3);
  label(CONTAINER_NUM_PAGES, "5", true);
  label(CONTAINER_ROW, "1", true);
  condition(CONTAINER_COLUMN, 1, true, true);

  generation = work.SnapshotGuiWork();
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    panel->AllocResources();
  }
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  auto* duplicate =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(duplicate);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(providers.GetGUIControlsInfoProvider().CanObserveIndexedContainerGeometry(
        WINDOW_ID, CGUIInfo(CONTAINER_NUM_PAGES, CHILD_ID), true));
    EXPECT_FALSE(providers.GetGUIControlsInfoProvider().CanObserveIndexedContainerGeometry(
        WINDOW_ID, CGUIInfo(CONTAINER_NUM_PAGES, 0), true));
  }
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;
  ASSERT_TRUE(window->RemoveControl(panel));
  generation = work.SnapshotGuiWork();
  panel->SetWidth(100);
  panel->AllocResources();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  delete panel;

  // The known list implementations also own their cached geometry, but
  // wrapping lists may change the render-copy topology independently.
  auto* list =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(list);
  label(CONTAINER_NUM_ALL_ITEMS, "0", true);
  label(CONTAINER_NUM_ITEMS, "0", true);
  label(CONTAINER_NUM_PAGES, "0", true);
  ASSERT_TRUE(window->RemoveControl(list));
  delete list;

  auto* fixed = new CGUIFixedListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL,
                                           CScroller(0), 0, 0, 0, 0, FixedListAlignY::CENTER);
  window->AddControl(fixed);
  label(CONTAINER_NUM_ALL_ITEMS, "0", true);
  label(CONTAINER_NUM_PAGES, "0", true);
  ASSERT_TRUE(window->RemoveControl(fixed));
  delete fixed;

  auto* wrapping = new CGUIWrappingListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100,
                                                 VERTICAL, CScroller(0), 0, 0);
  window->AddControl(wrapping);
  label(CONTAINER_NUM_ALL_ITEMS, "0", false);
  label(CONTAINER_NUM_PAGES, "0", false);
}

TEST(TestGUIProcessingObservation, IndexedQuiescentScrollingRequiresPublishedTimerTransitions)
{
  using namespace std::chrono_literals;
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& providers = gui.GetInfoManager().GetInfoProviders();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* list =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(list);
  list->SetPageControl(DEFAULT_CONTROL_ID);
  list->SetVisible(true, true);
  const CGUIInfo query(CONTAINER_SCROLLING, CHILD_ID);
  const auto check = [&](bool expected, bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    bool value = !expected;
    ASSERT_TRUE(providers.GetBool(value, nullptr, WINDOW_ID, query));
    EXPECT_EQ(value, expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(false, true);

  // An empty list clamps the page request back to offset zero. The page
  // timer must publish even though neither the cursor nor offset changes.
  const int selected = list->GetSelectedItem();
  auto generation = work.SnapshotGuiWork();
  CGUIMessage page(GUI_MSG_PAGE_CHANGE, DEFAULT_CONTROL_ID, CHILD_ID, 1);
  ASSERT_TRUE(list->OnMessage(page));
  EXPECT_EQ(list->GetSelectedItem(), selected);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true, false);

  // Page timer processing is outside the visible-control Process branch.
  // Hide the list so the test does not need to render or lay out its items.
  list->SetVisible(false);
  CDirtyRegionList dirty;
  std::optional<KODI::GUILIB::GUIProcessingObservation::Clock::time_point> deadline;
  {
    GUIProcessingObservationScope scope;
    list->DoProcess(1, dirty);
    deadline = scope.GetObservation().earliestDeadline;
  }
  ASSERT_TRUE(deadline);
  std::this_thread::sleep_until(*deadline + 5ms);
  generation = work.SnapshotGuiWork();
  {
    GUIProcessingObservationScope scope;
    list->DoProcess(2, dirty);
    EXPECT_FALSE(scope.GetObservation().earliestDeadline);
  }
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false, true);
  generation = work.SnapshotGuiWork();
  list->DoProcess(3, dirty);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  auto* duplicate =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(duplicate);
  check(false, false);
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(providers.GetGUIControlsInfoProvider().CanObserveIndexedContainerScrolling(
        WINDOW_ID, CGUIInfo(CONTAINER_SCROLLING, 0)));
  }
  ASSERT_TRUE(window->RemoveControl(list));
  delete list;
}

TEST(TestGUIProcessingObservation, ImplicitFocusedContainerConditionRequiresPublishedCachedFocus)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& providers = gui.GetInfoManager().GetInfoProviders();
  auto& work = port.current->WorkAvailable();
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* first = new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100,
                                      VERTICAL, CScroller(0), 0);
  auto* second = new CGUIListContainer(WINDOW_ID, DEFAULT_CONTROL_ID, 0, 0, 100, 100,
                                       VERTICAL, CScroller(0), 0);
  window->AddControl(first);
  window->AddControl(second);
  CFileItemList items;
  items.Add(std::make_shared<CFileItem>("First"));
  items.Add(std::make_shared<CFileItem>("Second"));
  CGUIMessage bind(GUI_MSG_LABEL_BIND, WINDOW_ID, DEFAULT_CONTROL_ID, 1, 0, &items);
  ASSERT_TRUE(second->OnMessage(bind));

  const CGUIInfo position(CONTAINER_POSITION, 0, 0);
  const CGUIInfo scrolling(CONTAINER_SCROLLING, 0);
  const auto check = [&](const CGUIInfo& query, bool expected, bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    bool value = !expected;
    ASSERT_TRUE(providers.GetBool(value, nullptr, WINDOW_ID, query));
    EXPECT_EQ(value, expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto publishFocus = [&](CGUIControl* control)
  {
    control->SetFocus(true);
    CGUIMessage focused(GUI_MSG_FOCUSED, WINDOW_ID, control->GetID());
    ASSERT_TRUE(window->OnMessage(focused));
  };

  // Recursive discovery alone does not establish authority.
  first->SetFocus(true);
  ASSERT_FALSE(window->HasPublishedCachedFocusID());
  check(position, true, false);
  auto generation = work.SnapshotGuiWork();
  publishFocus(first);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(position, true, true);
  check(scrolling, false, true);

  generation = work.SnapshotGuiWork();
  publishFocus(second);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(position, false, true);
  check(scrolling, false, true);

  // Focus loss invalidates the qualified route before recursive discovery.
  generation = work.SnapshotGuiWork();
  second->SetFocus(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  first->SetFocus(true);
  check(position, true, false);
  publishFocus(first);
  check(position, true, true);

  auto* duplicate = new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100,
                                          VERTICAL, CScroller(0), 0);
  window->AddControl(duplicate);
  check(position, true, false);
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;
  check(position, true, true);

  // The implicit label route is media-view selection, not focused control.
  GUIProcessingObservationScope scope(std::nullopt, true);
  EXPECT_FALSE(providers.GetGUIControlsInfoProvider().CanObserveIndexedContainerCursor(
      WINDOW_ID, position));
  EXPECT_FALSE(providers.GetGUIControlsInfoProvider().CanObserveImplicitFocusedContainerCondition(
      WINDOW_ID, CGUIInfo(CONTAINER_SUBITEM, 0)));
}

TEST(TestGUIProcessingObservation, MediaViewSelectionPublishesEffectiveRouteChanges)
{
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* marker = new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100,
                                       VERTICAL, CScroller(0), 0);
  window->AddControl(marker);
  marker->SetVisible(true, true);
  CGUIListContainer first(WINDOW_ID, CHILD_ID + 10, 0, 0, 100, 100,
                          VERTICAL, CScroller(0), 0);
  CGUIListContainer second(WINDOW_ID, CHILD_ID + 11, 0, 0, 100, 100,
                           VERTICAL, CScroller(0), 0);
  const auto condition = "Control.IsVisible(" + std::to_string(CHILD_ID) + ")";
  first.SetVisibleCondition(condition);
  second.SetVisibleCondition(condition);
  ASSERT_TRUE(first.HasVisibleCondition());
  ASSERT_TRUE(second.HasVisibleCondition());

  // Seed the already-established view route without requiring localisation of
  // the view-as button. Detached fixture controls isolate view publication
  // from ordinary indexed control visibility notifications.
  class CEstablishedView : public CGUIViewControl
  {
  public:
    void Seed(CGUIControl& a, CGUIControl& b)
    {
      Reset();
      AddView(&a);
      AddView(&b);
      m_visibleViews = {&a, &b};
      m_currentView = 0;
    }
  } view;
  view.SetParentWindow(*window);
  view.Seed(first, second);
  ASSERT_EQ(view.GetCurrentControl(), first.GetID());
  auto generation = work.SnapshotGuiWork();
  view.SetCurrentView(first.GetID());
  ASSERT_EQ(view.GetCurrentControl(), first.GetID());
  ASSERT_EQ(view.GetViewModeCount(), 2);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  // Rebuilding the visible collection can remove the effective route without
  // assigning a new m_currentView. The early return must still publish.
  marker->SetVisible(false);
  generation = work.SnapshotGuiWork();
  view.SetCurrentView(first.GetID());
  EXPECT_EQ(view.GetCurrentControl(), -1);
  EXPECT_EQ(view.GetViewModeCount(), 0);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  view.SetCurrentView(first.GetID());
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  view.Seed(first, second);
  generation = work.SnapshotGuiWork();
  view.Reset();
  EXPECT_EQ(view.GetCurrentControl(), -1);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  generation = work.SnapshotGuiWork();
  view.Reset();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  // Neither a legacy ID-only caller nor an unregistered same-ID object owns
  // a native publication route.
  view.SetParentWindow(WINDOW_ID);
  view.Seed(first, second);
  generation = work.SnapshotGuiWork();
  view.Reset();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  CGUIWindow unregistered(WINDOW_ID, "");
  view.SetParentWindow(unregistered);
  view.Seed(first, second);
  generation = work.SnapshotGuiWork();
  view.Reset();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
}

TEST(TestGUIProcessingObservation, ImplicitMediaViewRequiresPublishedSelection)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& providers = gui.GetInfoManager().GetInfoProviders();
  auto& work = port.current->WorkAvailable();
  auto* window = new CGUIMediaWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* first = new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100,
                                      VERTICAL, CScroller(0), 0);
  auto* second = new CGUIListContainer(WINDOW_ID, CHILD_ID + 10, 0, 0, 100, 100,
                                       VERTICAL, CScroller(0), 0);
  window->AddControl(first);
  window->AddControl(second);
  CFileItemList items;
  items.Add(std::make_shared<CFileItem>("First"));
  items.Add(std::make_shared<CFileItem>("Second"));
  CGUIMessage bind(GUI_MSG_LABEL_BIND, WINDOW_ID, second->GetID(), 0, 0, &items);
  ASSERT_TRUE(second->OnMessage(bind));

  // Seed an established native media view without calling localisation or
  // the directory loader. Pointer-to-member access preserves the actual
  // concrete media-window type; it does not add production test APIs.
  class CMediaAccess : public CGUIMediaWindow
  {
  public:
    static auto ViewMember() { return &CMediaAccess::m_viewControl; }
  };
  class CViewAccess : public CGUIViewControl
  {
  public:
    static auto VisibleMember() { return &CViewAccess::m_visibleViews; }
    static auto IndexMember() { return &CViewAccess::m_currentView; }
  };
  auto& view = window->*CMediaAccess::ViewMember();
  const auto seed = [&](int index)
  {
    view.Reset();
    view.AddView(first);
    view.AddView(second);
    view.*CViewAccess::VisibleMember() = {first, second};
    view.*CViewAccess::IndexMember() = index;
  };
  const CGUIInfo count(CONTAINER_NUM_ALL_ITEMS, 0);
  const CGUIInfo scrolling(CONTAINER_SCROLLING, 0);
  const auto checkLabel = [&](const CGUIInfo& query, const std::string& expected, bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    std::string value;
    ASSERT_TRUE(providers.GetLabel(value, nullptr, WINDOW_ID, query, nullptr));
    EXPECT_EQ(value, expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto checkScrolling = [&](bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    bool value = true;
    ASSERT_TRUE(providers.GetBool(value, nullptr, WINDOW_ID, scrolling));
    EXPECT_FALSE(value);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  view.SetParentWindow(WINDOW_ID);
  seed(0);
  ASSERT_EQ(window->GetViewContainerID(), first->GetID());
  checkLabel(count, "0", false);
  checkScrolling(false);

  view.SetParentWindow(*window);
  checkLabel(count, "0", true);
  checkScrolling(true);
  auto generation = work.SnapshotGuiWork();
  view.Reset();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(providers.GetGUIControlsInfoProvider().CanObserveImplicitMediaView(
        WINDOW_ID, count, true));
  }
  seed(1);
  checkLabel(count, "2", true);
  checkScrolling(true);
  checkLabel(CGUIInfo(CONTAINER_NUM_ITEMS, 0), "2", false);

  auto* duplicate = new CGUIListContainer(WINDOW_ID, second->GetID(), 0, 0, 100, 100,
                                          VERTICAL, CScroller(0), 0);
  window->AddControl(duplicate);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(providers.GetGUIControlsInfoProvider().CanObserveImplicitMediaView(
        WINDOW_ID, count, true));
  }
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;
  checkLabel(count, "2", true);
  view.Reset();
}

TEST(TestGUIProcessingObservation, OwnedStaticMetadataChangesPublishOnOwnerTraversal)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};
  auto* list =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(list);
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  list->LoadLayout(layout.RootElement());
  list->AllocResources();
  CXBMCTinyXML content;
  ASSERT_TRUE(content.Parse(std::string{
      R"(<content><item><label>Movies</label><property name="id">movies</property></item></content>)"}));
  list->SetListProvider(std::make_unique<CStaticListProvider>(content.RootElement(), WINDOW_ID));
  constexpr unsigned int flags = INFOFLAG_LISTITEM_CONTAINER | INFOFLAG_LISTITEM_WRAP;
  const auto row = list->GetListItem(0, flags);
  ASSERT_TRUE(row);
  const auto verify = [&](bool changed)
  {
    const auto generation = work.SnapshotGuiWork();
    GUIProcessingObservationScope scope(std::nullopt, true);
    list->UpdateListProvider();
    if (changed)
      EXPECT_GT(work.SnapshotGuiWork(), generation);
    else
      EXPECT_EQ(work.SnapshotGuiWork(), generation);
    EXPECT_EQ(list->GetListItem(0, flags), row);
    EXPECT_EQ(list->GetSelectedItem(), 0);
    EXPECT_FALSE(scope.GetObservation().earliestDeadline);
  };
  verify(false);
  row->SetProperty("id", CVariant("changed"));
  verify(true);
  verify(false);
  row->SetProperty("id", CVariant("changed"));
  verify(false);
  auto props = row->GetProperties();
  props["id"] = CVariant("replacement");
  row->SetProperties(props);
  verify(true);
  row->SetProperties(props);
  verify(false);
  row->ClearProperty("id");
  verify(true);
  row->ClearProperty("id");
  verify(false);
  row->SetProperty("id", CVariant("new"));
  verify(true);
  row->ClearProperties();
  verify(true);
  row->ClearProperties();
  verify(false);
  row->SetArt("poster", "poster.png");
  verify(true);
  row->SetArtFallback("fanart", "poster");
  EXPECT_EQ(row->GetArt("fanart"), "poster.png");
  verify(true);
  row->SetArtFallback("fanart", "poster");
  verify(false);
  row->ClearArt();
  EXPECT_TRUE(row->GetArt("fanart").empty());
  verify(true);
  row->ClearArt();
  verify(false);
  row->SetLabel("New label");
  verify(true);
  row->SetLabel("New label");
  verify(false);

  std::unique_ptr<CGUIListItem> clone(row->Clone());
  ASSERT_TRUE(clone);
  clone->SetProperty("id", CVariant("clone"));
  verify(false);

  // A removed row no longer participates in this provider's publication.
  CXBMCTinyXML replacement;
  ASSERT_TRUE(replacement.Parse(std::string{
      R"(<content><item><label>Replacement</label></item></content>)"}));
  list->SetListProvider(
      std::make_unique<CStaticListProvider>(replacement.RootElement(), WINDOW_ID));
  const auto generation = work.SnapshotGuiWork();
  row->SetProperty("id", CVariant("retired"));
  list->UpdateListProvider();
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  EXPECT_NE(list->GetListItem(0, flags), row);
  ASSERT_TRUE(window->RemoveControl(list));
  delete list;
}

TEST(TestGUIProcessingObservation, OwnedStaticMetadataWakeFollowsProviderLifetime)
{
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};
  auto* list =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(list);
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  list->LoadLayout(layout.RootElement());
  list->AllocResources();
  CXBMCTinyXML content;
  ASSERT_TRUE(content.Parse(std::string{
      R"(<content><item><label>Movies</label><property name="id">movies</property></item></content>)"}));
  const auto install = [&]()
  {
    list->SetListProvider(std::make_unique<CStaticListProvider>(content.RootElement(), WINDOW_ID));
  };
  install();
  constexpr unsigned int flags = INFOFLAG_LISTITEM_CONTAINER | INFOFLAG_LISTITEM_WRAP;
  auto row = list->GetListItem(0, flags);
  ASSERT_TRUE(row);
  auto generation = work.SnapshotGuiWork();
  row->SetProperty("id", CVariant("changed"));
  EXPECT_GT(work.SnapshotGuiWork(), generation); // No provider traversal yet.
  generation = work.SnapshotGuiWork();
  row->SetProperty("id", CVariant("changed"));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  std::unique_ptr<CGUIListItem> clone(row->Clone());
  ASSERT_TRUE(clone);
  clone->SetLabel("Clone");
  EXPECT_EQ(work.SnapshotGuiWork(), generation);

  ASSERT_TRUE(window->RemoveControl(list));
  generation = work.SnapshotGuiWork();
  row->SetLabel("Detached");
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  window->AddControl(list);
  generation = work.SnapshotGuiWork();
  row->SetLabel("Attached");
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  install();
  const auto replacement = list->GetListItem(0, flags);
  ASSERT_TRUE(replacement);
  ASSERT_NE(replacement, row);
  generation = work.SnapshotGuiWork();
  row->SetProperty("id", CVariant("Retired"));
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  replacement->SetArt("poster", "poster.png");
  EXPECT_GT(work.SnapshotGuiWork(), generation);

  // Foreign shared rows never acquire an XML-owned publication lease.
  auto foreign = std::make_shared<CGUIStaticItem>(CFileItem{});
  list->SetListProvider(std::make_unique<CStaticListProvider>(
      std::vector<CGUIStaticItemPtr>{foreign}));
  generation = work.SnapshotGuiWork();
  foreign->SetLabel("Foreign");
  replacement->SetLabel("Retired replacement");
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  install();
  row = list->GetListItem(0, flags);
  ASSERT_TRUE(row);
  ASSERT_TRUE(window->RemoveControl(list));
  delete list;
  generation = work.SnapshotGuiWork();
  row->SetLabel("After destruction");
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
}


TEST(TestGUIProcessingObservation, SelectedMetadataAbsenceRequiresPublishedSelection)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* list = new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100,
                                     VERTICAL, CScroller(0), 0);
  window->AddControl(list);
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  list->LoadLayout(layout.RootElement());
  list->AllocResources();
  auto indexed = info.Register("String.IsEmpty(Container(" + std::to_string(CHILD_ID) +
                                   ").ListItem.Art(fanart))", WINDOW_ID);
  auto implicit = info.Register("String.IsEmpty(Container.ListItem.Property(fanartcode))", WINDOW_ID);
  auto plain = info.Register("String.IsEqual(ListItem.Property(hdrtype.2),dolbyvision)", WINDOW_ID);
  auto duration = info.Register("String.IsEmpty(ListItem.Duration)", WINDOW_ID);
  auto stereo = info.Register("ListItem.IsStereoscopic", WINDOW_ID);
  auto relative = info.Register("String.IsEmpty(Container.ListItem(1).Art(fanart))", WINDOW_ID);
  ASSERT_TRUE(indexed && implicit && plain && duration && stereo && relative);
  const auto check = [&](const INFO::InfoPtr& expression, bool value, bool complete,
                         const CGUIListItem* supplied = nullptr)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID, supplied), value);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(indexed, true, true);
  list->SetFocus(true);
  ASSERT_FALSE(window->HasPublishedCachedFocusID());
  check(implicit, true, false);
  CGUIMessage focused(GUI_MSG_FOCUSED, WINDOW_ID, CHILD_ID);
  ASSERT_TRUE(window->OnMessage(focused));
  check(implicit, true, true);
  check(plain, false, true);
  check(duration, true, true);
  check(stereo, false, true);
  check(relative, true, false);

  CFileItem supplied("External");
  supplied.SetProperty("hdrtype.2", CVariant("dolbyvision"));
  check(plain, true, false, &supplied);
  check(plain, false, true);

  auto generation = port.current->WorkAvailable().SnapshotGuiWork();
  CFileItemList items;
  auto item = std::make_shared<CFileItem>("Populated");
  item->SetArt("fanart", "image.jpg");
  item->SetProperty("hdrtype.2", CVariant("dolbyvision"));
  items.Add(item);
  CGUIMessage bind(GUI_MSG_LABEL_BIND, WINDOW_ID, CHILD_ID, 0, 0, &items);
  ASSERT_TRUE(list->OnMessage(bind));
  ASSERT_TRUE(list->GetListItem(0));
  EXPECT_GT(port.current->WorkAvailable().SnapshotGuiWork(), generation);
  check(indexed, false, false);
  check(plain, true, false);
  check(stereo, false, false);
  generation = port.current->WorkAvailable().SnapshotGuiWork();
  CGUIMessage reset(GUI_MSG_LABEL_RESET, WINDOW_ID, CHILD_ID);
  ASSERT_TRUE(list->OnMessage(reset));
  EXPECT_GT(port.current->WorkAvailable().SnapshotGuiWork(), generation);
  check(indexed, true, true);
  check(plain, false, true);

  auto* duplicate = new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100,
                                          VERTICAL, CScroller(0), 0);
  window->AddControl(duplicate);
  check(indexed, true, false);
  check(implicit, true, false);
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;
  check(indexed, true, true);
}

TEST(TestGUIProcessingObservation, SelectedMetadataMapsUseNativeStaticAndPanelOwnership)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto plain = info.Register("String.IsEqual(ListItem.Property(hdrtype.2),dolbyvision)", WINDOW_ID);
  auto art = info.Register("String.IsEmpty(Container.ListItem.Art(fanart))", WINDOW_ID);
  auto fanartCode = info.Register("String.IsEmpty(Container.ListItem.Property(fanartcode))", WINDOW_ID);
  auto tag = info.Register("String.IsEmpty(ListItem.Duration)", WINDOW_ID);
  ASSERT_TRUE(plain && art && fanartCode && tag);
  const auto check = [&](const INFO::InfoPtr& expression, bool value, bool complete,
                         const CGUIListItem* supplied = nullptr)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID, supplied), value);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  for (bool panel : {false, true})
  {
    SCOPED_TRACE(panel ? "panel" : "fixed list");
    CGUIBaseContainer* control = panel
        ? static_cast<CGUIBaseContainer*>(new CGUIPanelContainer(
              WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0))
        : static_cast<CGUIBaseContainer*>(new CGUIFixedListContainer(
              WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0,
              0, 0, 0, FixedListAlignY::CENTER));
    window->AddControl(control);
    CXBMCTinyXML layout;
    ASSERT_TRUE(layout.Parse(std::string{
        R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
    control->LoadLayout(layout.RootElement());
    control->AllocResources();
    CXBMCTinyXML content;
    ASSERT_TRUE(content.Parse(std::string{R"(<content><item><label>Movies</label></item><item><label>TV</label></item></content>)"}));
    control->SetListProvider(std::make_unique<CStaticListProvider>(content.RootElement(), WINDOW_ID));
    control->SetFocus(true);
    CGUIMessage focused(GUI_MSG_FOCUSED, WINDOW_ID, CHILD_ID);
    ASSERT_TRUE(window->OnMessage(focused));
    auto row = control->GetListItem(0);
    ASSERT_TRUE(row);
    ASSERT_TRUE(control->OwnsPublishedStaticMetadata(*row));
    check(plain, false, true);
    check(art, true, true);
    check(fanartCode, true, true);
    check(tag, true, true);
    auto generation = work.SnapshotGuiWork();
    row->SetProperty("hdrtype.2", CVariant("dolbyvision"));
    EXPECT_GT(work.SnapshotGuiWork(), generation);
    check(plain, true, true);
    generation = work.SnapshotGuiWork();
    row->SetProperty("hdrtype.2", CVariant("dolbyvision"));
    EXPECT_EQ(work.SnapshotGuiWork(), generation);
    // Worker wake only, not simultaneous metadata access.
    std::thread worker([&] { row->SetArt("fanart", "image.jpg"); });
    worker.join();
    EXPECT_GT(work.SnapshotGuiWork(), generation);
    check(art, false, true);
    generation = work.SnapshotGuiWork();
    row->SetProperty("fanartcode", CVariant("new"));
    EXPECT_GT(work.SnapshotGuiWork(), generation);
    check(fanartCode, false, true);
    CFileItem external("External");
    external.SetProperty("hdrtype.2", CVariant("dolbyvision"));
    check(plain, true, false, &external);
    CGUIMessage select(GUI_MSG_ITEM_SELECT, WINDOW_ID, CHILD_ID, 1);
    ASSERT_TRUE(control->OnMessage(select));
    ASSERT_NE(control->GetListItem(0), row);
    check(plain, false, true);
    check(art, true, true);
    check(fanartCode, true, true);
    std::vector<CGUIStaticItemPtr> supplied{std::make_shared<CGUIStaticItem>(external)};
    control->SetListProvider(std::make_unique<CStaticListProvider>(supplied));
    EXPECT_FALSE(control->OwnsPublishedStaticMetadata(*row));
    generation = work.SnapshotGuiWork();
    row->ClearProperty("hdrtype.2");
    EXPECT_EQ(work.SnapshotGuiWork(), generation);
    check(plain, true, false);
    ASSERT_TRUE(window->RemoveControl(control));
    delete control;
  }
}

TEST(TestGUIProcessingObservation, NativeGroupListCountRequiresPublishedFocusability)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};
  auto* group = new CGUIControlGroupList(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, 0, 0,
                                         VERTICAL, false, 0, CScroller(0));
  window->AddControl(group);
  auto* nested = new CGUIControlGroup(WINDOW_ID, DEFAULT_CONTROL_ID, 0, 0, 100, 100);
  auto* list = new CGUIListContainer(WINDOW_ID, DEFAULT_CONTROL_ID + 50, 0, 0, 100, 100,
                                     VERTICAL, CScroller(0), 0);
  nested->AddControl(list);
  group->AddControl(nested);
  group->SetVisible(true, true);
  nested->SetVisible(true, true);
  list->SetVisible(true, true);
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  list->LoadLayout(layout.RootElement());
  list->AllocResources();
  const auto expr = info.Register("Integer.IsGreater(Container(" + std::to_string(CHILD_ID) +
                                  ").NumItems,0)", WINDOW_ID);
  ASSERT_TRUE(expr);
  const auto check = [&](bool expected, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expr->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  check(false, true);
  CXBMCTinyXML content;
  ASSERT_TRUE(content.Parse(std::string{R"(<content><item><label>One</label></item></content>)"}));
  auto generation = work.SnapshotGuiWork();
  list->SetListProvider(std::make_unique<CStaticListProvider>(content.RootElement(), WINDOW_ID));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(true, true);
  generation = work.SnapshotGuiWork();
  list->SetEnabled(false);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false, true);
  list->SetEnabled(true);
  check(true, true);
  generation = work.SnapshotGuiWork();
  nested->SetVisible(false, true);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(false, true);
  nested->SetVisible(true, true);
  check(true, true);
  class OpaqueList : public CGUIListContainer
  {
  public:
    OpaqueList() : CGUIListContainer(WINDOW_ID, DEFAULT_CONTROL_ID + 51, 0, 0, 100, 100,
                                    VERTICAL, CScroller(0), 0) {}
  };
  auto* opaque = new OpaqueList;
  group->AddControl(opaque);
  check(true, false);
  ASSERT_TRUE(group->RemoveControl(opaque));
  delete opaque;
  check(true, true);
  ASSERT_TRUE(window->RemoveControl(group));
  delete group;
}

TEST(TestGUIProcessingObservation, NativeSelectedRowDisplayLabelsUsePublishedOwnership)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};
  auto* control = new CGUIFixedListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL,
                                             CScroller(0), 0, 0, 0, 0, FixedListAlignY::CENTER);
  window->AddControl(control);
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  control->LoadLayout(layout.RootElement());
  control->AllocResources();
  CXBMCTinyXML content;
  ASSERT_TRUE(content.Parse(std::string{R"(<content><item><label>Movies</label></item></content>)"}));
  control->SetListProvider(std::make_unique<CStaticListProvider>(content.RootElement(), WINDOW_ID));
  control->SetFocus(true);
  CGUIMessage focused(GUI_MSG_FOCUSED, WINDOW_ID, CHILD_ID);
  ASSERT_TRUE(window->OnMessage(focused));
  auto row = std::dynamic_pointer_cast<CFileItem>(control->GetListItem(0));
  ASSERT_TRUE(row);
  ASSERT_TRUE(control->OwnsPublishedStaticMetadata(*row));
  ASSERT_FALSE(row->HasMutableMediaTags());

  row->SetSortLabel(std::wstring(L"Movies"));
  const auto read = [&](const std::string& name, const std::string& expected, bool complete)
  {
    const int label = info.TranslateString(name);
    ASSERT_GT(label, 0) << name;
    for (bool image : {false, true})
    {
      info.ResetCache();
      GUIProcessingObservationScope scope(std::nullopt, true);
      EXPECT_EQ(image ? info.GetImage(label, WINDOW_ID) : info.GetLabel(label, WINDOW_ID), expected)
          << name;
      EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete) << name;
    }
  };
  for (const auto& prefix : {std::string("ListItem."),
                             "Container(" + std::to_string(CHILD_ID) + ").ListItem."})
  {
    read(prefix + "SortLetter", "M", true);
    for (const auto* name : {"VideoResolution", "VideoAspect", "AudioChannels"})
      read(prefix + name, "", true);
  }
  auto generation = work.SnapshotGuiWork();
  row->SetSortLabel(std::wstring(L"Shows"));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  read("ListItem.SortLetter", "S", true);
  // A supplied row is not authority, even when it is the same object.
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(info.GetItemLabel(row.get(), WINDOW_ID, LISTITEM_SORT_LETTER), "S");
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  }
  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(row->GetVideoInfoTag());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  read("ListItem.SortLetter", "S", true);
  // The populated-tag path remains conservative. Do not assume provider
  // values for empty allocated tags; just inspect the actual read witness.
  for (const auto* name : {"VideoResolution", "VideoAspect", "AudioChannels"})
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    info.GetLabel(info.TranslateString(std::string("ListItem.") + name), WINDOW_ID);
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete) << name;
  }
  *row = CFileItem{};
  ASSERT_FALSE(row->HasMutableMediaTags());
  read("ListItem.VideoResolution", "", true);
  ASSERT_TRUE(window->RemoveControl(control));
  delete control;
}

TEST(TestGUIProcessingObservation, NativeStaticTagAbsencePublishesPresenceTransitions)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};
  auto* control = new CGUIFixedListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL,
                                             CScroller(0), 0, 0, 0, 0, FixedListAlignY::CENTER);
  window->AddControl(control);
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  control->LoadLayout(layout.RootElement());
  control->AllocResources();
  CXBMCTinyXML content;
  ASSERT_TRUE(content.Parse(std::string{R"(<content><item><label>Movies</label></item></content>)"}));
  control->SetListProvider(std::make_unique<CStaticListProvider>(content.RootElement(), WINDOW_ID));
  control->SetFocus(true);
  CGUIMessage focused(GUI_MSG_FOCUSED, WINDOW_ID, CHILD_ID);
  ASSERT_TRUE(window->OnMessage(focused));
  auto row = std::dynamic_pointer_cast<CFileItem>(control->GetListItem(0));
  ASSERT_TRUE(row);
  ASSERT_TRUE(control->OwnsPublishedStaticMetadata(*row));
  ASSERT_FALSE(row->HasMutableMediaTags());

  const auto check = [&](const INFO::InfoPtr& expression, bool value, bool complete,
                         const CGUIListItem* supplied = nullptr)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID, supplied), value);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  for (const auto* label : {"Premiered", "Year", "Duration", "VideoCodec", "AudioCodec",
                            "AudioLanguage", "SubtitleLanguage", "Studio"})
  {
    auto expression = info.Register(std::string("String.IsEmpty(ListItem.") + label + ")", WINDOW_ID);
    ASSERT_TRUE(expression);
    check(expression, true, true);
  }
  const auto readDirect = [&](int label, bool complete, bool scoped)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    GUIProcessingObservationScope::PublishedStaticRowScope rowScope(scoped ? row.get() : nullptr);
    info.GetItemLabel(row.get(), WINDOW_ID, label);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  for (const auto label : {LISTITEM_LABEL, LISTITEM_SORT_LETTER, LISTITEM_VIDEO_RESOLUTION,
                           LISTITEM_VIDEO_ASPECT, LISTITEM_AUDIO_CHANNELS})
  {
    readDirect(label, true, true);
    readDirect(label, false, false);
  }
  auto sortGeneration = work.SnapshotGuiWork();
  row->SetSortLabel(std::wstring(L"New sort label"));
  EXPECT_GT(work.SnapshotGuiWork(), sortGeneration);
  sortGeneration = work.SnapshotGuiWork();
  row->SetSortLabel(std::wstring(L"New sort label"));
  EXPECT_EQ(work.SnapshotGuiWork(), sortGeneration);
  auto year = info.Register("String.IsEmpty(ListItem.Year)", WINDOW_ID);
  auto stereo = info.Register("ListItem.IsStereoscopic", WINDOW_ID);
  ASSERT_TRUE(year && stereo);
  check(stereo, false, true);
  row->SetProperty("stereomode", CVariant("left_right"));
  check(stereo, true, true);
  CFileItem external;
  check(year, true, false, &external);

  auto generation = work.SnapshotGuiWork();
  auto* tag = row->GetVideoInfoTag();
  ASSERT_TRUE(tag);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(row->HasMutableMediaTags());
  check(year, true, false); // Empty but mutable tag cannot certify absence.
  tag->SetYear(2026);
  check(year, false, false);
  generation = work.SnapshotGuiWork();
  EXPECT_EQ(row->GetVideoInfoTag(), tag);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  *row = CFileItem{};
  ASSERT_FALSE(row->HasMutableMediaTags());
  check(year, true, true);

  generation = work.SnapshotGuiWork();
  ASSERT_TRUE(row->GetMusicInfoTag());
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_TRUE(row->HasMutableMediaTags());
  // No claim about mutable music-tag contents, even while empty.
  auto duration = info.Register("String.IsEmpty(ListItem.Duration)", WINDOW_ID);
  ASSERT_TRUE(duration);
  check(duration, true, false);
  *row = CFileItem{};
  generation = work.SnapshotGuiWork();
  external.GetVideoInfoTag()->SetYear(2026);
  *row = external;
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(year, false, false);
  ASSERT_TRUE(window->RemoveControl(control));
  delete control;
}

TEST(TestGUIProcessingObservation, AnonymousFocusAndAbsentControlUsePublishedTopology)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};
  auto* group = new CGUIControlGroup(WINDOW_ID, GROUP_ID, 0, 0, 100, 100);
  window->AddControl(group);
  auto* label = new CGUILabelControl(WINDOW_ID, 0, 0, 0, 100, 100, CLabelInfo{}, false, false);
  group->AddControl(label);
  const auto check = [&](const std::string& text, bool expected, bool complete)
  {
    auto expression = info.Register(text, WINDOW_ID);
    ASSERT_TRUE(expression);
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected) << text;
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete) << text;
  };
  const auto focus = "ControlGroup(" + std::to_string(GROUP_ID) + ").HasFocus(0)";
  check(focus, false, true);
  auto generation = work.SnapshotGuiWork();
  label->SetFocus(true); // even non-focusable controls inherit mutable SetFocus
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(focus, true, true);
  generation = work.SnapshotGuiWork();
  label->SetFocus(true);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  ASSERT_TRUE(group->RemoveControl(label));
  check(focus, false, true);
  generation = work.SnapshotGuiWork();
  label->SetFocus(false);
  EXPECT_EQ(work.SnapshotGuiWork(), generation);
  delete label;
  const std::string visible = "Control.IsVisible(799)";
  check(visible, false, true);
  check("String.IsEmpty(Control.GetLabel(799))", true, true);
  auto* added = new CGUILabelControl(WINDOW_ID, 799, 0, 0, 100, 100, CLabelInfo{}, false, false);
  generation = work.SnapshotGuiWork();
  group->AddControl(added);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  check(visible, true, true);
  ASSERT_TRUE(group->RemoveControl(added));
  delete added;
  check(visible, false, true);
}

TEST(TestGUIProcessingObservation, IndexedStaticPropertyDependencyRequiresOwnedXmlItem)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();

  auto* window = new CTestAnimatedWindow(WINDOW_ID);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* list =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(list);
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  list->LoadLayout(layout.RootElement());
  list->AllocResources();
  CXBMCTinyXML content;
  ASSERT_TRUE(content.Parse(std::string{
      R"(<content><item><label>Movies</label><property name="id">movies</property><property name="dynamic">$INFO[Window.Property(test)]</property></item><item><label>TV</label><property name="id">tvshows</property></item></content>)"}));
  list->SetListProvider(std::make_unique<CStaticListProvider>(content.RootElement(), WINDOW_ID));
  ASSERT_EQ(list->GetRows(), 2u);
  constexpr unsigned int selectedWrapFlags = INFOFLAG_LISTITEM_CONTAINER | INFOFLAG_LISTITEM_WRAP;
  const auto selectedId = [&]()
  {
    const auto item = list->GetListItem(0, selectedWrapFlags);
    return item ? item->GetProperty("id").asString() : std::string{};
  };
  ASSERT_EQ(list->GetSelectedItem(), 0);
  ASSERT_EQ(selectedId(), "movies");

  const std::string property = "Container(" + std::to_string(CHILD_ID) + ").ListItem.Property(id)";
  auto movies = info.Register("String.IsEqual(" + property + ",movies)", WINDOW_ID);
  auto empty = info.Register("String.IsEmpty(" + property + ")", WINDOW_ID);
  auto dynamic = info.Register("String.IsEmpty(Container(" + std::to_string(CHILD_ID) +
                                  ").ListItem.Property(dynamic))",
                              WINDOW_ID);
  ASSERT_TRUE(movies);
  ASSERT_TRUE(empty);
  ASSERT_TRUE(dynamic);

  unsigned int propertyCheck = 0;
  const auto check = [&](bool expected, bool complete, const CGUIListItem* supplied = nullptr)
  {
    SCOPED_TRACE(testing::Message() << "propertyCheck=" << propertyCheck++
                                    << " expected=" << expected << " complete=" << complete
                                    << " supplied=" << supplied);
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(movies->Get(WINDOW_ID, supplied), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  info.ResetCache();
  check(true, true);
  const auto xmlMovies = list->GetListItem(0, selectedWrapFlags);
  ASSERT_TRUE(xmlMovies);
  xmlMovies->SetProperty("id", CVariant("changed"));
  info.ResetCache();
  check(false, false);
  xmlMovies->SetProperty("id", CVariant("movies"));
  info.ResetCache();
  check(true, true);
  xmlMovies->ClearProperty("id");
  info.ResetCache();
  check(false, false);
  xmlMovies->SetProperty("id", CVariant("movies"));
  info.ResetCache();
  check(true, true);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(empty->Get(WINDOW_ID));
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    dynamic->Get(WINDOW_ID);
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  }

  auto generation = work.SnapshotGuiWork();
  CGUIMessage select(GUI_MSG_ITEM_SELECT, WINDOW_ID, CHILD_ID, 1);
  ASSERT_TRUE(list->OnMessage(select));
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  ASSERT_EQ(list->GetSelectedItem(), 1);
  ASSERT_EQ(selectedId(), "tvshows");
  // The wake is consumed by the next GUI processing pass, which starts by
  // resetting condition caches. Until that pass, the previous value remains
  // the cached value in the current processing generation.
  check(true, true);
  // Selection publication wakes GUI processing; the next window-manager pass
  // resets condition caches before evaluating the changed selection.
  info.ResetCache();
  check(false, true);

  CFileItem explicitItem("Movies");
  explicitItem.SetProperty("id", CVariant("movies"));
  check(true, false, &explicitItem);
  check(false, true);

  auto* duplicate =
      new CGUIListContainer(WINDOW_ID, CHILD_ID, 0, 0, 100, 100, VERTICAL, CScroller(0), 0);
  window->AddControl(duplicate);
  info.ResetCache();
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    movies->Get(WINDOW_ID);
    EXPECT_FALSE(scope.GetObservation().informationDependenciesComplete);
  }
  ASSERT_TRUE(window->RemoveControl(duplicate));
  delete duplicate;

  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool answer{false};
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string& value,
                  const CFileItem*,
                  int,
                  const CGUIInfo& query,
                  std::string*) const override
    {
      if (!answer || query.GetInfo() != LISTITEM_PROPERTY)
        return false;
      value = "movies";
      return true;
    }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  info.RegisterInfoProvider(&foreign);
  check(false, false);
  foreign.answer = true;
  info.ResetCache();
  check(true, false);
  info.UnregisterInfoProvider(&foreign);
  check(false, true);

  // Identical property values on externally supplied static items are not
  // evidence that the XML provider owns all future property mutations.
  std::vector<CGUIStaticItemPtr> external{std::make_shared<CGUIStaticItem>(explicitItem)};
  list->SetListProvider(std::make_unique<CStaticListProvider>(external));
  info.ResetCache();
  check(true, false);

  CXBMCTinyXML duplicatePropertyContent;
  ASSERT_TRUE(duplicatePropertyContent.Parse(std::string{
      R"(<content><item><label>Movies</label><property name="id">movies</property><property name="id">movies</property></item></content>)"}));
  list->SetListProvider(std::make_unique<CStaticListProvider>(
      duplicatePropertyContent.RootElement(), WINDOW_ID));
  info.ResetCache();
  check(true, false);

  ASSERT_TRUE(window->RemoveControl(list));
  delete list;
  info.ResetCache();
  check(false, false);
}

TEST(TestGUIProcessingObservation, DynamicControlLabelReplaysExactNestedDependencies)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  auto& work = port.current->WorkAvailable();
  CGUITexture::Register(
      [](float x, float y, float width, float height, const CTextureInfo& texture)
      { return new CImageWakeTestGUITexture(x, y, width, height, texture); },
      {});
  struct ResetTextureFactory
  {
    ~ResetTextureFactory() { CGUITexture::Register({}, {}); }
  } resetTextureFactory;
  auto* window = new CGUIWindow(WINDOW_ID, "");
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_ID); }
  } cleanup{manager};

  auto* group = new CGUIControlGroup(WINDOW_ID, 2000, 0, 0, 100, 100);
  auto* radio = new CGUIRadioButtonControl(
      WINDOW_ID, 799, 0, 0, 10, 10, CTextureInfo{}, CTextureInfo{}, CLabelInfo{},
      CTextureInfo{}, CTextureInfo{}, CTextureInfo{}, CTextureInfo{}, CTextureInfo{},
      CTextureInfo{});
  radio->SetVisible(true);
  group->AddControl(radio);
  window->AddControl(group);
  auto* label = new CGUILabelControl(WINDOW_ID, 18900, 0, 0, 100, 20, CLabelInfo{}, false, false);
  window->AddControl(label);

  auto visible = info.Register("Control.IsVisible(799)", WINDOW_ID);
  auto groupFocus = info.Register("ControlGroup(2000).HasFocus", WINDOW_ID);
  auto labelEmpty = info.Register("String.IsEmpty(Control.GetLabel(18900))", WINDOW_ID);
  ASSERT_TRUE(visible && groupFocus && labelEmpty);
  std::string currentCheck;
  const auto check = [&](const INFO::InfoPtr& expression, bool expected, bool complete)
  {
    SCOPED_TRACE(currentCheck);
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    // The second read uses the condition cache and must replay its witness.
    EXPECT_EQ(expression->Get(WINDOW_ID), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  currentCheck = "visible";
  check(visible, true, true);
  currentCheck = "group unfocused";
  check(groupFocus, false, true);
  auto generation = work.SnapshotGuiWork();
  radio->SetFocus(true);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  currentCheck = "group focused";
  check(groupFocus, true, true);

  // A dynamic fallback is rejected because the GUIInfoLabel cache may not
  // evaluate that fallback on the same traversal where its primary changes.
  label->SetInfo(CGUIInfoLabel("$INFO[Container.SortMethod]",
                               "$INFO[Container.CurrentItem]"));
  currentCheck = "dynamic fallback";
  check(labelEmpty, true, false);
  for (const auto* dependency : {"Container.SortMethod", "Container.CurrentItem",
                                 "Container.NumItems"})
  {
    label->SetInfo(CGUIInfoLabel("$INFO[" + std::string{dependency} + "]"));
    currentCheck = dependency;
    check(labelEmpty, true, true);
  }

  class ForeignProvider : public CGUIInfoProvider
  {
  public:
    bool InitCurrentItem(CFileItem*) override { return false; }
    bool GetLabel(std::string& value,
                  const CFileItem*,
                  int,
                  const CGUIInfo& query,
                  std::string*) const override
    {
      if (query.GetInfo() != CONTAINER_SORT_METHOD)
        return false;
      value = "foreign sort";
      return true;
    }
    bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
    bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  } foreign;
  info.RegisterInfoProvider(&foreign);
  label->SetInfo(CGUIInfoLabel("$INFO[Container.SortMethod]"));
  currentCheck = "foreign provider";
  check(labelEmpty, false, false);
  info.UnregisterInfoProvider(&foreign);

  // A known empty explicit list is qualified through its published count.
  constexpr int containerId = 6401;
  auto* list = new CGUIListContainer(WINDOW_ID, containerId, 0, 0, 100, 100,
                                     VERTICAL, CScroller(0), 0);
  window->AddControl(list);
  label->SetInfo(CGUIInfoLabel("$INFO[Container(6401).NumItems]"));
  currentCheck = "explicit empty container";
  check(labelEmpty, false, true);

  // Populated counts and duplicate identities do not inherit absence authority.
  CFileItemList items;
  items.Add(std::make_shared<CFileItem>("populated row"));
  CGUIMessage bind(GUI_MSG_LABEL_BIND, WINDOW_ID, containerId, 0, 0, &items);
  ASSERT_TRUE(list->OnMessage(bind));
  currentCheck = "populated explicit container";
  check(labelEmpty, false, false);
  auto* duplicate = new CGUIListContainer(WINDOW_ID, containerId, 0, 0, 100, 100,
                                          VERTICAL, CScroller(0), 0);
  window->AddControl(duplicate);
  currentCheck = "duplicate container";
  check(labelEmpty, false, false);

  auto* duplicateRadio = new CGUIRadioButtonControl(
      WINDOW_ID, 799, 0, 0, 10, 10, CTextureInfo{}, CTextureInfo{}, CLabelInfo{},
      CTextureInfo{}, CTextureInfo{}, CTextureInfo{}, CTextureInfo{}, CTextureInfo{},
      CTextureInfo{});
  window->AddControl(duplicateRadio);
  currentCheck = "duplicate radio";
  check(visible, true, false);
  auto* duplicateGroup = new CGUIControlGroup(WINDOW_ID, 2000, 0, 0, 100, 100);
  window->AddControl(duplicateGroup);
  currentCheck = "duplicate group";
  check(groupFocus, true, false);
}

TEST(TestGUIProcessingObservation, WeatherDataUsesIdleRefreshDeadline)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  using Clock = std::chrono::steady_clock;
  CTestWinSystem winSystem;
  CScopedWinSystemRegistration winRegistration(winSystem);
  CScopedGUIRegistration guiRegistration;
  CScopedSettingsComponentRegistration settingsRegistration;
  // Weather registers callbacks before reading the addon setting. Populate the
  // isolated registry first so registration cannot create null setting entries.
  auto* settings = CServiceBroker::GetSettingsComponent()->GetSettings()->GetSettingsManager();
  auto section = std::make_shared<CSettingSection>("weather", settings);
  auto category = std::make_shared<CSettingCategory>("test", settings);
  auto group = std::make_shared<CSettingGroup>("test", settings);
  ASSERT_TRUE(settings->AddSetting(
      std::make_shared<CSettingInt>(CSettings::SETTING_WEATHER_CURRENTLOCATION, 0, 1, settings),
      section, category, group));
  ASSERT_TRUE(settings->AddSetting(
      std::make_shared<CSettingString>(CSettings::SETTING_WEATHER_ADDON, 0, "", settings),
      section, category, group));
  ASSERT_TRUE(settings->AddSetting(
      std::make_shared<CSettingAction>(CSettings::SETTING_WEATHER_ADDONSETTINGS, 0, settings),
      section, category, group));
  CScopedAppMessengerRegistration messengerRegistration;
  CScopedImageWakePort port;
  CTestGUIComponent gui;
  auto& work = port.current->WorkAvailable();
  class TestServices : public CServiceManager
  {
  public:
    TestServices()
    {
      m_addonMgr = std::make_unique<ADDON::CAddonMgr>();
      m_weatherManager = std::make_unique<CWeatherManager>(*m_addonMgr);
    }
  };
  struct RestoreServices
  {
    RestoreServices() : previous(std::move(g_application.m_ServiceManager))
    {
      g_application.m_ServiceManager = std::make_unique<TestServices>();
    }
    ~RestoreServices()
    {
      g_application.m_ServiceManager.reset();
      g_application.m_ServiceManager = std::move(previous);
    }
    std::unique_ptr<CServiceManager> previous;
  } restore;
  struct RestoreJobs
  {
    RestoreJobs() { CServiceBroker::UnregisterJobManager(); }
    ~RestoreJobs()
    {
      if (previous)
        CServiceBroker::RegisterJobManager(previous);
    }
    std::shared_ptr<CJobManager> previous{CServiceBroker::GetJobManager()};
  } restoreJobs;
  auto& weather = CServiceBroker::GetWeatherManager();
  auto& windows = gui.GetWindowManager();
  auto* window = new CGUIWindow(WINDOW_WEATHER, "");
  ASSERT_TRUE(windows.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    ~Cleanup() { manager.Remove(WINDOW_WEATHER); }
  } cleanup{windows};
  window->SetProperty("Current.Temperature", CVariant("12"));
  auto& providers = gui.GetInfoManager().GetInfoProviders();
  const CGUIInfo query(WEATHER_DATA, std::string("Current.Temperature"));
  // The normal information-manager route always supplies a current file item.
  // Earlier providers inspect its tags even for a weather query.
  const CFileItem currentItem;
  const auto check = [&](bool complete)
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    std::string value;
    EXPECT_TRUE(providers.GetLabel(value, &currentItem, WINDOW_ID, query, nullptr, true));
    EXPECT_EQ(value, "12");
    const auto observation = scope.GetObservation();
    EXPECT_EQ(observation.informationDependenciesComplete, complete);
    return observation.earliestDeadline;
  };
  const auto interval = std::chrono::milliseconds(CWeatherManager::WEATHER_REFRESH_INTERVAL_MS);
  const auto before = Clock::now();
  // Seed the loader's completion deadline only. No live weather job is needed.
  weather.CInfoLoader::OnJobComplete(0, true, nullptr);
  const auto after = Clock::now();
  const auto deadline = check(true);
  ASSERT_TRUE(deadline);
  EXPECT_GE(*deadline, before + interval);
  EXPECT_LE(*deadline, after + interval);
  EXPECT_EQ(check(true), deadline);

  auto generation = work.SnapshotGuiWork();
  weather.Refresh();
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  // Job admission is deliberately unavailable. The due read must not certify sleep.
  EXPECT_FALSE(check(false));
  weather.CInfoLoader::OnJobComplete(0, true, nullptr);
  EXPECT_TRUE(check(true));
  generation = work.SnapshotGuiWork();
  weather.OnJobAbort(0, nullptr);
  EXPECT_GT(work.SnapshotGuiWork(), generation);
  EXPECT_FALSE(check(false));
}
