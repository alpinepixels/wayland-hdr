/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "addons/Skin.h"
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
#include "dialogs/GUIDialogSeekBar.h"
#include "FileItem.h"
#include "FileItemList.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIAudioManager.h"
#include "guilib/GUIControl.h"
#include "guilib/GUIControlGroup.h"
#include "guilib/GUIDialog.h"
#include "guilib/GUIFont.h"
#include "guilib/GUIMultiImage.h"
#include "guilib/GUIProcessingObservation.h"
#include "guilib/guiinfo/GUIInfoProvider.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "pvr/guilib/guiinfo/PVRGUIInfo.h"
#include "pvr/addons/PVRClient.h"
#include "peripherals/Peripherals.h"
#include "guilib/GUITexture.h"
#include "guilib/Texture.h"
#include "guilib/IDirtyRegionSolver.h"
#include "guilib/IWindowManagerCallback.h"
#include "GUIInfoManager.h"
#include "guilib/GUIWindow.h"
#include "guilib/WindowIDs.h"
#include "games/controllers/ControllerManager.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/InputManager.h"
#include "interfaces/AnnouncementManager.h"
#include "jobs/JobManager.h"
#include "messaging/ApplicationMessenger.h"
#include "rendering/RenderSystem.h"
#include "settings/AdvancedSettings.h"
#include "settings/dialogs/GUIDialogSettingsBase.h"
#include "cores/DataCacheCore.h"
#include "cores/VideoPlayer/VideoPlayer.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "input/mouse/MouseStat.h"
#include "settings/SettingsComponent.h"
#include "guilib/GUIWindowManager.h"
#include "resources/ResourcesComponent.h"
#include "threads/Thread.h"
#include "video/windows/GUIWindowFullScreen.h"
#include "windowing/WinSystem.h"
#include "utils/Variant.h"
#include "utils/XBMCTinyXML.h"
#include "utils/TimeFormat.h"
#include "utils/GpuTelemetryStore.h"
#include "utils/ResourceTelemetry.h"
#include "video/VideoInfoTag.h"
#include "windows/GUIMediaWindow.h"
#include "windows/GUIWindowPointer.h"

#include <array>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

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

  // Loss of processed state must fail closed.
  mediaInfo->SetProcessed(false);
  EXPECT_FALSE(manager.HasStableVideoOsd());

  mediaInfo->SetProcessed(true);

  // Other dialogs remain outside the qualified set.
  manager.RegisterDialog(unrelated);
  unrelated->SetRunning(true);
  unrelated->SetProcessed(true);

  EXPECT_FALSE(manager.HasStableVideoOsd());
  EXPECT_FALSE(manager.HasStableVideoOsd(true));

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
    void SetClosingForTest(bool closing) { m_closing = closing; }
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

  auto* window = new CTestAnimatedWindow(windowId, eligible);
  auto* osd = new CTestRunningDialog(WINDOW_DIALOG_VIDEO_OSD);

  ASSERT_TRUE(manager.Add(window));
  ASSERT_TRUE(manager.Add(osd));

  manager.ActivateWindow(windowId);
  ASSERT_EQ(manager.GetActiveWindow(), windowId);

  // An unprocessed or newly activated window cannot qualify.
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());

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
  if (!eligible)
    return;

  // Dormant OSD dirtiness is irrelevant to the active window composition.
  osd->MarkDirtyRegion();
  ASSERT_TRUE(osd->IsControlDirty());
  ASSERT_FALSE(osd->IsDialogRunning());

  EXPECT_TRUE(manager.CanRetainGuiOnlyWindow());
  EXPECT_TRUE(osd->IsControlDirty());

  // Dirty state appearing after Process must reject reuse.
  window->MarkDirtyRegion();
  ASSERT_TRUE(window->IsControlDirty());
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());

  settleWindow();
  ASSERT_TRUE(manager.CanRetainGuiOnlyWindow());

  // SetInvalid may arrive after Process without setting the dirty-state bit.
  window->SetInvalid();
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  settleWindow();
  ASSERT_TRUE(manager.CanRetainGuiOnlyWindow());

  window->SetCustom(true);
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
  window->SetCustom(false);
  EXPECT_TRUE(manager.CanRetainGuiOnlyWindow());

  // Explicit invalidation remains an independent obligation.
  manager.MarkDirty();
  EXPECT_TRUE(manager.HasPendingInvalidation());
  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());

  settleWindow();
  ASSERT_TRUE(manager.CanRetainGuiOnlyWindow());

  // Dialog admission must invalidate the previous composition.
  manager.RegisterDialog(osd);
  osd->SetRunning(true);

  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());

  osd->SetRunning(false);
  manager.RemoveDialog(WINDOW_DIALOG_VIDEO_OSD);

  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());

  settleWindow();
  EXPECT_TRUE(manager.CanRetainGuiOnlyWindow());

  manager.Remove(WINDOW_DIALOG_VIDEO_OSD);
  manager.Remove(windowId);

  EXPECT_FALSE(manager.CanRetainGuiOnlyWindow());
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

  // A forced zero-age reconstruction of already processed content needs no
  // global invalidation (for example, a new subtitle publication).
  ASSERT_FALSE(manager.HasPendingInvalidation());
  ASSERT_FALSE(fullscreen->IsControlDirty());
  ASSERT_FALSE(info->IsControlDirty());
  manager.RequestGuiPublication();
  manager.RequestGuiPublication();
  ASSERT_TRUE(manager.HasPendingGuiPublication());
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
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing(true));
  settle();
  EXPECT_TRUE(manager.CanDeferFullscreenVideoProcessing(true));
  manager.MarkDirty();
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
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing());
  settle();
  EXPECT_FALSE(manager.CanDeferFullscreenVideoProcessing(true));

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
    void SetClosingForTest(bool closing) { m_closing = closing; }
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
    void SetClosingForTest(bool value) { m_closing = value; }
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
  dialog->SetProperty("xmlfile", "test-visibility.xml");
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
  const auto beforeRename = work.SnapshotGuiWork();
  dialog->SetProperty("xmlfile", "test-other.xml");
  EXPECT_GT(work.SnapshotGuiWork(), beforeRename);
  checkNamed(false);
  dialog->SetProperty("xmlfile", "test-visibility.xml");
  checkNamed(true);
  const auto afterRegister = work.SnapshotGuiWork();
  manager.RegisterDialog(dialog);
  EXPECT_EQ(work.SnapshotGuiWork(), afterRegister);
  manager.RemoveDialog(WINDOW_DIALOG_SEEK_BAR);
  EXPECT_GT(work.SnapshotGuiWork(), afterRegister);
  check(false, true);
  checkVisibility(false);
  checkNamed(false);
  manager.Remove(WINDOW_DIALOG_SEEK_BAR);
  auto* ordinary = new CGUIDialog(WINDOW_DIALOG_SEEK_BAR, "", DialogModalityType::MODELESS);
  ASSERT_TRUE(manager.Add(ordinary));
  manager.RegisterDialog(ordinary);
  check(true, true);
  checkVisibility(true);
  manager.RemoveDialog(WINDOW_DIALOG_SEEK_BAR);
  check(false, true);
  checkVisibility(false);
  // Exercise the real history producer through ordinary window navigation,
  // not the window manager's private history helpers.
  ASSERT_TRUE(manager.Add(new CTestAnimatedWindow(WINDOW_HOME)));
  ASSERT_TRUE(manager.Add(new CTestAnimatedWindow(WINDOW_FULLSCREEN_VIDEO)));
  manager.ActivateWindow(WINDOW_HOME);
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_HOME);
  expression = info.Register("Window.IsActive(FullscreenVideo)", WINDOW_ID);
  ASSERT_TRUE(expression);
  check(false, true);
  const auto beforeHistory = work.SnapshotGuiWork();
  manager.ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
  manager.AfterRender();
  manager.FrameMove();
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_FULLSCREEN_VIDEO);
  EXPECT_GT(work.SnapshotGuiWork(), beforeHistory);
  check(true, true);
  const auto afterHistory = work.SnapshotGuiWork();
  manager.PreviousWindow();
  manager.AfterRender();
  manager.FrameMove();
  ASSERT_EQ(manager.GetActiveWindow(), WINDOW_HOME);
  EXPECT_GT(work.SnapshotGuiWork(), afterHistory);
  check(false, true);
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
    void SetClosingForTest(bool value) { m_closing = value; }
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
