/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "guilib/GUIButtonControl.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIDialog.h"
#include "dialogs/GUIDialogSlider.h"
#include "guilib/GUILabel.h"
#include "guilib/GUIListContainer.h"
#include "guilib/GUIProcessingObservation.h"
#include "guilib/listproviders/DirectoryProvider.h"
#include "guilib/listproviders/MultiProvider.h"
#include "guilib/listproviders/StaticProvider.h"
#include "utils/XBMCTinyXML.h"
#include "guilib/GUITexture.h"
#include "guilib/GUIToggleButtonControl.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "interfaces/legacy/Control.h"
#include "interfaces/legacy/LanguageHook.h"
#include "interfaces/legacy/ModuleXbmc.h"
#include "interfaces/legacy/ModuleXbmcgui.h"
#include "interfaces/legacy/ListItem.h"
#include "interfaces/legacy/Window.h"
#include "interfaces/legacy/WindowException.h"
#include "messaging/ApplicationMessenger.h"
#include "music/tags/MusicInfoTag.h"
#include "rendering/RenderSystem.h"
#include "utils/Variant.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <chrono>
#include <future>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>

#include <gtest/gtest.h>

namespace
{

class DisposalProbeHook final : public XBMCAddon::LanguageHook
{
public:
  void DelayedCallOpen() override
  {
    ++opens;
    if (onOpen)
      onOpen();
  }
  void DelayedCallClose() override { ++closes; }
  void RegisterPlayerCallback(IPlayerCallback*) override {}
  void UnregisterPlayerCallback(IPlayerCallback*) override {}
  void RegisterMonitorCallback(XBMCAddon::xbmc::Monitor*) override {}
  void UnregisterMonitorCallback(XBMCAddon::xbmc::Monitor*) override {}
  bool WaitForEvent(CEvent&, unsigned int) override
  {
    ++waits;
    return waitResult;
  }
  void MakePendingCalls() override
  {
    if (onPending)
      onPending();
  }

  bool WaitForModal(CEvent& action,
                    CEvent& shutdown,
                    const std::function<bool()>& active) override
  {
    return onModal ? onModal(action, shutdown, active) : false;
  }

  std::function<bool(CEvent&, CEvent&, const std::function<bool()>&)> onModal;
  std::function<void()> onPending;
  unsigned int waits{0};
  bool waitResult{false};
  std::function<void()> onOpen;
  unsigned int opens{0};
  unsigned int closes{0};
};

constexpr int WINDOW_ID = 5000;
constexpr int BUTTON_ID = 5001;
constexpr int TOGGLE_ID = 5002;

class CTestRenderSystem : public CRenderSystemBase
{
public:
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

class CTestGUITexture : public CGUITexture
{
public:
  CTestGUITexture(float posX, float posY, float width, float height, const CTextureInfo& texture)
    : CGUITexture(posX, posY, width, height, texture)
  {
  }
  CGUITexture* Clone() const override { return new CTestGUITexture(*this); }

protected:
  void Begin(KODI::UTILS::COLOR::Color color) override {}
  void Draw(float* x,
            float* y,
            float* z,
            const CRect& texture,
            const CRect& diffuse,
            int orientation) override
  {
  }
  void End() override {}
};

class CTestGUIComponent : public CGUIComponent
{
public:
  CTestGUIComponent() : CGUIComponent(false)
  {
    m_pWindowManager = std::make_unique<CGUIWindowManager>();
    // The window code under test dereferences it through CServiceBroker::GetGUI()
    m_guiInfoManager = std::make_unique<CGUIInfoManager>();
    CServiceBroker::RegisterGUI(this);
  }
};

class TestWindowGetControl : public ::testing::Test
{
protected:
  void SetUp() override
  {
    // CGUIButtonControl's constructor calls CGUITexture::CreateTexture, which throws unregistered
    CGUITexture::Register(
        [](float posX, float posY, float width, float height,
           const CTextureInfo& texture) -> CGUITexture*
        { return new CTestGUITexture(posX, posY, width, height, texture); },
        [](const CRect&, KODI::UTILS::COLOR::Color, CTexture*, const CRect*, float, bool) {});

    CServiceBroker::RegisterWinSystem(&m_winSystem);
    m_gui = std::make_unique<CTestGUIComponent>();

    const CTextureInfo texture;
    const CLabelInfo label;
    auto* window = new CGUIWindow(WINDOW_ID, "");
    window->AddControl(
        new CGUIButtonControl(WINDOW_ID, BUTTON_ID, 0, 0, 10, 10, texture, texture, label));
    window->AddControl(new CGUIToggleButtonControl(WINDOW_ID, TOGGLE_ID, 0, 0, 10, 10, texture,
                                                   texture, texture, texture, label));
    CServiceBroker::GetGUI()->GetWindowManager().Add(window);
  }

  void TearDown() override
  {
    // CGUIWindowManager::DeInitialize locks the gfx context, so the window system outlives the GUI
    m_gui.reset();
    CServiceBroker::UnregisterWinSystem();
  }

private:
  CTestWinSystem m_winSystem;
  std::unique_ptr<CTestGUIComponent> m_gui;
};

} // namespace

TEST_F(TestWindowGetControl, ButtonWrapsAsControlButton)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);

  XBMCAddon::xbmcgui::Control* control = nullptr;
  ASSERT_NO_THROW(control = window.getControl(BUTTON_ID));
  ASSERT_NE(control, nullptr);
  EXPECT_NE(dynamic_cast<XBMCAddon::xbmcgui::ControlButton*>(control), nullptr);
}

TEST_F(TestWindowGetControl, ToggleButtonWrapsAsControlButton)
{
  XBMCAddon::xbmcgui::Window window(WINDOW_ID);

  XBMCAddon::xbmcgui::Control* control = nullptr;
  ASSERT_NO_THROW(control = window.getControl(TOGGLE_ID));
  ASSERT_NE(control, nullptr);
  EXPECT_NE(dynamic_cast<XBMCAddon::xbmcgui::ControlButton*>(control), nullptr);
}


TEST_F(TestWindowGetControl, ExistingWindowProxyPreservesBorrowedWindow)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();

  CGUIWindow* original = manager.GetWindow(WINDOW_ID);

  ASSERT_NE(original, nullptr);

  for (int i = 0; i < 256; ++i)
  {
    SCOPED_TRACE(i);

    {
      XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);

      wrapper.setProperty("proxyownership", "retained");

      EXPECT_EQ("retained", wrapper.getProperty("proxyownership"));

      if (i % 2 == 0)
      {
        wrapper.dispose();
        wrapper.dispose();
      }
    }

    // The independently owned proxy has retired. The
    // underlying borrowed GUI window must remain intact.
    ASSERT_EQ(manager.GetWindow(WINDOW_ID), original);

    EXPECT_NE(original->GetControl(BUTTON_ID), nullptr);
    EXPECT_NE(original->GetControl(TOGGLE_ID), nullptr);
  }

  // Confirm the same native window remains accessible
  // through a newly constructed wrapper.
  {
    XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);

    EXPECT_EQ("retained", wrapper.getProperty("proxyownership"));

    ASSERT_NE(wrapper.getControl(BUTTON_ID), nullptr);
  }

  EXPECT_EQ(manager.GetWindow(WINDOW_ID), original);
}

// Run off the GUI process thread, as ordinary Python invokers do.
TEST_F(TestWindowGetControl, BorrowedWindowWithoutControlsDisposesLocally)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* original = manager.GetWindow(WINDOW_ID);
  ASSERT_NE(original, nullptr);
  std::thread worker([]
  {
    ASSERT_FALSE(CServiceBroker::GetAppMessenger()->IsProcessThread());
    XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
    {
      XBMCAddon::SetLanguageHookGuard language(hook.get());
      XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);
      wrapper.setProperty("proxyownership", "preserved");
      EXPECT_EQ("preserved", wrapper.getProperty("proxyownership"));
      hook->opens = hook->closes = 0;
      wrapper.dispose();
      wrapper.dispose();
    }
    EXPECT_EQ(hook->opens, 0u);
    EXPECT_EQ(hook->closes, 0u);
  });
  worker.join();
  ASSERT_EQ(manager.GetWindow(WINDOW_ID), original);
  EXPECT_NE(original->GetControl(BUTTON_ID), nullptr);
  XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);
  EXPECT_EQ("preserved", wrapper.getProperty("proxyownership"));
}

TEST_F(TestWindowGetControl, BorrowedWindowWithControlsStillInvalidatesThem)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* original = manager.GetWindow(WINDOW_ID);
  ASSERT_NE(original, nullptr);
  std::thread worker([]
  {
    ASSERT_FALSE(CServiceBroker::GetAppMessenger()->IsProcessThread());
    XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
    {
      XBMCAddon::SetLanguageHookGuard language(hook.get());
      XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);
      XBMCAddon::AddonClass::Ref<XBMCAddon::xbmcgui::Control> control(
          wrapper.getControl(BUTTON_ID));
      ASSERT_TRUE(control.isNotNull());
      EXPECT_EQ(control->getId(), BUTTON_ID);
      hook->opens = hook->closes = 0;
      wrapper.dispose();
      EXPECT_EQ(control->getId(), 0);
      EXPECT_EQ(hook->opens, 1u);
      EXPECT_EQ(hook->closes, 1u);
      wrapper.dispose();
    }
    EXPECT_EQ(hook->opens, 1u);
    EXPECT_EQ(hook->closes, 1u);
  });
  worker.join();
  ASSERT_EQ(manager.GetWindow(WINDOW_ID), original);
  EXPECT_NE(original->GetControl(BUTTON_ID), nullptr);
}


TEST(TestListItemBatch, PropertiesUseOneBoundary)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  for (bool exposed : {false, true})
  {
    SCOPED_TRACE(exposed ? "native exposure" : "private preparation");
    XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
    XBMCAddon::xbmcgui::ListItem batch("", "", "", true);
    XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
    XBMCAddon::xbmcgui::ListItem scalar("", "", "", true);
    ASSERT_EQ(batch.GetLanguageHook(), hook.get());
    ASSERT_EQ(scalar.GetLanguageHook(), hook.get());
    XBMCAddon::Properties values;
    values["MixedCase"] = "value";
    values["StartOffset"] = "2.5";
    values["fanart_image"] = "fanart.jpg";
    CFileItemPtr nativeBatch;
    CFileItemPtr nativeScalar;
    if (exposed)
    {
      nativeBatch = batch.GetItemForNativeUse();
      nativeScalar = scalar.GetItemForNativeUse();
      ASSERT_NE(nativeBatch, nullptr);
      ASSERT_NE(nativeScalar, nullptr);
    }
    hook->opens = hook->closes = 0;
    batch.setProperties(values);
    EXPECT_EQ(hook->opens, exposed ? 1u : 0u);
    EXPECT_EQ(hook->closes, exposed ? 1u : 0u);
    for (const auto& entry : values)
      scalar.setProperty(entry.first.c_str(), entry.second);
    for (const auto& entry : values)
      EXPECT_EQ(batch.getProperty(entry.first.c_str()), scalar.getProperty(entry.first.c_str()));
    EXPECT_EQ(batch.getProperty("mixedcase"), "value");
    EXPECT_EQ(batch.getArt("fanart"), "fanart.jpg");
  }
}

TEST(TestListItemBatch, ContextMenuUsesOneBoundary)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  for (bool exposed : {false, true})
  {
    SCOPED_TRACE(exposed ? "native exposure" : "private preparation");
    XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
    XBMCAddon::xbmcgui::ListItem item("", "", "", true);
    ASSERT_EQ(item.GetLanguageHook(), hook.get());
    using Entry = XBMCAddon::Tuple<XBMCAddon::String, XBMCAddon::String>;
    const std::vector<Entry> entries{{"one", "action1"}, {"two", "action2"},
                                     {"three", "action3"}};
    CFileItemPtr native;
    if (exposed)
    {
      native = item.GetItemForNativeUse();
      ASSERT_NE(native, nullptr);
    }
    hook->opens = hook->closes = 0;
    item.addContextMenuItems(entries);
    EXPECT_EQ(hook->opens, exposed ? 1u : 0u);
    EXPECT_EQ(hook->closes, exposed ? 1u : 0u);
    EXPECT_EQ(item.getProperty("contextmenulabel(0)"), "one");
    EXPECT_EQ(item.getProperty("contextmenuaction(1)"), "action2");
    EXPECT_EQ(item.getProperty("contextmenuaction(2)"), "action3");
  }
}

TEST(TestListItemBatch, EmptyAndInvalidBatchesPreserveSemantics)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item("", "", "", true);
  hook->opens = hook->closes = 0;
  item.setProperties({});
  item.addContextMenuItems({});
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
  using Entry = XBMCAddon::Tuple<XBMCAddon::String, XBMCAddon::String>;
  const std::vector<Entry> entries{Entry("valid", "action"), Entry("invalid"),
                                   Entry("unreachable", "action3")};
  EXPECT_THROW(item.addContextMenuItems(entries), XBMCAddon::xbmcgui::ListItemException);
  EXPECT_EQ(hook->opens, hook->closes);
  EXPECT_EQ(item.getProperty("contextmenulabel(0)"), "valid");
  EXPECT_EQ(item.getProperty("contextmenulabel(1)"), "");
  EXPECT_EQ(item.getProperty("contextmenulabel(2)"), "");
}

TEST_F(TestWindowGetControl, BorrowedPropertyReadsAvoidLanguageTransitions)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);
  wrapper.setProperty("MiXeD", "first");
  hook->opens = hook->closes = 0;
  EXPECT_EQ(wrapper.getProperty("mixed"), "first");
  EXPECT_EQ(wrapper.getProperty("MIXED"), "first");
  EXPECT_EQ(wrapper.getProperty("notpresent"), "");
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
  wrapper.setProperty("mixed", "second");
  EXPECT_EQ(wrapper.getProperty("mixed"), "second");
}

TEST_F(TestWindowGetControl, BorrowedPropertyReadRejectsReplacedRegistration)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  XBMCAddon::xbmcgui::Window old(WINDOW_ID);
  old.setProperty("identity", "old");
  manager.Remove(WINDOW_ID);
  EXPECT_THROW(old.getProperty("identity"), XBMCAddon::xbmcgui::WindowException);
  ASSERT_TRUE(manager.Add(new CGUIWindow(WINDOW_ID, "")));
  XBMCAddon::xbmcgui::Window replacement(WINDOW_ID);
  replacement.setProperty("identity", "new");
  EXPECT_EQ(replacement.getProperty("identity"), "new");
  EXPECT_THROW(old.getProperty("identity"), XBMCAddon::xbmcgui::WindowException);
}

namespace
{
class PropertyLockTestWindow : public CGUIWindow
{
public:
  explicit PropertyLockTestWindow(int id) : CGUIWindow(id, "") {}

  void HoldPropertyLock(std::promise<void>& ready, std::future<void>& released)
  {
    std::unique_lock<CCriticalSection> lock(*this);
    ready.set_value();
    released.wait_for(std::chrono::seconds(5));
  }
};
} // namespace

TEST_F(TestWindowGetControl, ContendedBorrowedPropertyReadUsesExistingBoundary)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  constexpr int id = WINDOW_ID + 10;
  auto* native = new PropertyLockTestWindow(id);
  ASSERT_TRUE(manager.Add(native));
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::Window wrapper(id);
  wrapper.setProperty("key", "value");
  std::promise<void> ready;
  std::promise<void> release;
  auto readyFuture = ready.get_future();
  auto released = release.get_future();
  std::thread holder([&] { native->HoldPropertyLock(ready, released); });
  readyFuture.wait();
  hook->opens = hook->closes = 0;
  hook->onOpen = [&] { release.set_value(); };
  EXPECT_EQ(wrapper.getProperty("key"), "value");
  holder.join();
  hook->onOpen = {};
  EXPECT_EQ(hook->opens, 1u);
  EXPECT_EQ(hook->closes, 1u);
  manager.Remove(id);
}


TEST_F(TestWindowGetControl, BorrowedConstructionAvoidsLanguageTransitions)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* native = manager.GetWindow(WINDOW_ID);
  ASSERT_NE(native, nullptr);
  native->SetProperty("identity", "original");
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
  EXPECT_EQ(wrapper.getProperty("identity"), "original");
  EXPECT_EQ(manager.GetWindow(WINDOW_ID), native);
}

TEST_F(TestWindowGetControl, ContendedBorrowedConstructionResolvesReplacement)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto& graphics = CServiceBroker::GetWinSystem()->GetGfxContext();
  constexpr int id = WINDOW_ID + 20;
  ASSERT_TRUE(manager.Add(new CGUIWindow(id, "")));
  std::promise<void> fallback;
  auto fallbackReady = fallback.get_future();
  std::thread worker;
  {
    std::unique_lock lock(graphics);
    worker = std::thread([&]
    {
      XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
      XBMCAddon::SetLanguageHookGuard language(hook.get());
      hook->onOpen = [&] { fallback.set_value(); };
      EXPECT_NO_THROW({
        XBMCAddon::xbmcgui::Window wrapper(id);
        hook->onOpen = {};
        EXPECT_EQ(hook->opens, 1u);
        EXPECT_EQ(hook->closes, 1u);
        EXPECT_EQ(wrapper.getProperty("identity"), "replacement");
      });
    });
    // The worker must open the language boundary before waiting for graphics.
    // Keep this wait bounded even if a regression blocks before opening it.
    const auto status = fallbackReady.wait_for(std::chrono::seconds(5));
    EXPECT_EQ(status, std::future_status::ready);
    if (status == std::future_status::ready)
    {
      manager.Remove(id);
      auto* replacement = new CGUIWindow(id, "");
      replacement->SetProperty("identity", "replacement");
      EXPECT_TRUE(manager.Add(replacement));
    }
  }
  worker.join();
  manager.Remove(id);
}

namespace
{
class DestructionProbeWindow : public CGUIWindow
{
public:
  DestructionProbeWindow(int id, std::shared_ptr<std::thread::id> destroyedOn)
    : CGUIWindow(id, ""), m_destroyedOn(std::move(destroyedOn))
  {
  }
  ~DestructionProbeWindow() override { *m_destroyedOn = std::this_thread::get_id(); }

private:
  std::shared_ptr<std::thread::id> m_destroyedOn;
};
} // namespace

TEST_F(TestWindowGetControl, BorrowedConstructionDoesNotRetainNativeWindow)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  constexpr int id = WINDOW_ID + 21;
  auto destroyedOn = std::make_shared<std::thread::id>();
  ASSERT_TRUE(manager.Add(new DestructionProbeWindow(id, destroyedOn)));
  XBMCAddon::xbmcgui::Window wrapper(id);
  manager.Remove(id);
  EXPECT_EQ(*destroyedOn, std::this_thread::get_id());
  EXPECT_THROW(wrapper.getProperty("identity"), XBMCAddon::xbmcgui::WindowException);
  ASSERT_TRUE(manager.Add(new CGUIWindow(id, "")));
  EXPECT_THROW(wrapper.getProperty("identity"), XBMCAddon::xbmcgui::WindowException);
  manager.Remove(id);
}

TEST_F(TestWindowGetControl, MissingBorrowedWindowStillThrows)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  constexpr int id = WINDOW_ID + 22;
  ASSERT_EQ(manager.GetWindow(id), nullptr);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  EXPECT_THROW((void)XBMCAddon::xbmcgui::Window(id), XBMCAddon::xbmcgui::WindowException);
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

TEST_F(TestWindowGetControl, CreatedWindowExhaustionRetainsLanguageBoundary)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  ASSERT_TRUE(manager.Add(new CGUIWindow(WINDOW_PYTHON_END, "")));
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  // Exercise the existing Window(-1) path without creating an owning
  // interceptor in this borrowed-window fixture.
  EXPECT_THROW((void)XBMCAddon::xbmcgui::Window(-1), XBMCAddon::xbmcgui::WindowException);
  EXPECT_EQ(hook->opens, 1u);
  EXPECT_EQ(hook->closes, 1u);
  manager.Remove(WINDOW_PYTHON_END);
}

TEST_F(TestWindowGetControl, PrivateListItemPreparationAvoidsLanguageTransitions)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item;
  XBMCAddon::Properties properties;
  properties["MiXeD"] = "value";
  properties["startoffset"] = "2.5";
  properties["fanart_image"] = "fanart.jpg";
  hook->opens = hook->closes = 0;
  item.setProperties(properties);
  item.setProperty("other", "second");
  item.setLabel2("label2");
  EXPECT_EQ(item.getLabel2(), "label2");
  EXPECT_EQ(item.getProperty("mixed"), "value");
  EXPECT_EQ(item.getProperty("other"), "second");
  EXPECT_EQ(item.getArt("fanart"), "fanart.jpg");
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

TEST_F(TestWindowGetControl, NativeListItemExposurePermanentlyRetiresPrivatePreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item;
  item.setProperty("key", "before");
  auto native = item.GetItemForNativeUse();
  EXPECT_EQ(native->GetProperty("key").asString(), "before");
  hook->opens = hook->closes = 0;
  item.setProperty("key", "published");
  EXPECT_EQ(native->GetProperty("key").asString(), "published");
  native.reset();
  EXPECT_EQ(item.getProperty("key"), "published");
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->closes, 2u);
}

TEST_F(TestWindowGetControl, BorrowedListItemRetainsLegacySynchronization)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  auto native = std::make_shared<CFileItem>();
  XBMCAddon::xbmcgui::ListItem item(native);
  hook->opens = hook->closes = 0;
  item.setProperty("key", "borrowed");
  EXPECT_EQ(item.getProperty("key"), "borrowed");
  EXPECT_EQ(native->GetProperty("key").asString(), "borrowed");
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->closes, 2u);
}

TEST_F(TestWindowGetControl, ListItemInfoTagAliasRetiresPrivatePreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item;
  std::unique_ptr<XBMCAddon::xbmc::InfoTagMusic> tag(item.getMusicInfoTag());
  ASSERT_NE(tag, nullptr);
  hook->opens = hook->closes = 0;
  item.setProperty("key", "after alias");
  EXPECT_EQ(item.getProperty("key"), "after alias");
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->closes, 2u);
}

TEST_F(TestWindowGetControl, ListItemUnknownOperationRetiresPrivatePreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item;
  hook->opens = hook->closes = 0;
  item.getDateTime(); // Still outside the audited local preparation operations.
  EXPECT_EQ(item.getLabel(), "");
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->closes, 2u);
}

TEST_F(TestWindowGetControl, ListItemNativeExposureSynchronizesPrivatePreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item;
  std::promise<void> started;
  auto ready = started.get_future();
  std::thread worker([&] {
    item.setProperty("key", "first");
    started.set_value();
    for (int i = 0; i < 100; ++i)
      item.setProperty("key", "final");
  });
  ready.wait();
  auto native = item.GetItemForNativeUse();
  worker.join();
  EXPECT_EQ(native->GetProperty("key").asString(), "final");
  hook->opens = hook->closes = 0;
  EXPECT_EQ(item.getProperty("key"), "final");
  EXPECT_EQ(hook->opens, 1u);
  EXPECT_EQ(hook->closes, 1u);
}

TEST_F(TestWindowGetControl, OffscreenListItemAdmitsPrivatePreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item("", "", "", true);
  XBMCAddon::Properties properties;
  properties["MiXeD"] = "value";
  hook->opens = hook->closes = 0;
  item.setProperties(properties);
  item.setLabel2("secondary");
  EXPECT_EQ(item.getProperty("mixed"), "value");
  EXPECT_EQ(item.getLabel2(), "secondary");
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

TEST_F(TestWindowGetControl, PrivateListItemLabelPreservesNativeSemantics)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item;
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  XBMCAddon::xbmcgui::ListItem parent("", "", "", true);
  ASSERT_EQ(item.GetLanguageHook(), hook.get());
  ASSERT_EQ(parent.GetLanguageHook(), hook.get());
  hook->opens = hook->closes = 0;
  item.setLabel("Caf\xc3\xa9");
  item.setProperty("key", "value");
  EXPECT_EQ(item.getLabel(), "Caf\xc3\xa9");
  parent.setLabel("..");
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
  auto native = item.GetItemForNativeUse();
  EXPECT_EQ(native->GetSortLabel(), L"Caf\u00e9");
  auto folder = parent.GetItemForNativeUse();
  EXPECT_TRUE(folder->IsParentFolder());
  EXPECT_TRUE(folder->IsFolder());
  EXPECT_TRUE(folder->IsLabelPreformatted());
  EXPECT_EQ(folder->GetLabel(), "..");
}

TEST_F(TestWindowGetControl, OffscreenListItemExposureRetiresPrivatePreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item("", "", "", true);
  item.setLabel("private");
  auto native = item.GetItemForNativeUse();
  EXPECT_EQ(native->GetLabel(), "private");
  native.reset();
  hook->opens = hook->closes = 0;
  item.setLabel("published");
  EXPECT_EQ(item.getLabel(), "published");
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->closes, 2u);
}

TEST_F(TestWindowGetControl, OffscreenListItemInfoTagAliasRetiresPrivatePreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item("", "", "", true);
  item.setLabel("private");
  std::unique_ptr<XBMCAddon::xbmc::InfoTagMusic> tag(item.getMusicInfoTag());
  ASSERT_NE(tag, nullptr);
  hook->opens = hook->closes = 0;
  item.setProperty("key", "after alias");
  EXPECT_EQ(item.getProperty("key"), "after alias");
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->closes, 2u);
}

TEST_F(TestWindowGetControl, VideoTagAliasesSharePrivatePreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item("", "", "", true);
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  std::unique_ptr<XBMCAddon::xbmc::InfoTagVideo> tag(item.getVideoInfoTag());
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  std::unique_ptr<XBMCAddon::xbmc::InfoTagVideo> second(item.getVideoInfoTag());
  ASSERT_EQ(item.GetLanguageHook(), hook.get());
  ASSERT_EQ(tag->GetLanguageHook(), hook.get());
  ASSERT_EQ(second->GetLanguageHook(), hook.get());
  tag->setTitle(" Title ");
  tag->setPlot("Plot");
  tag->setYear(2026);
  tag->setRating(8.5f, 42, "test", true);
  tag->setUniqueID("id", "test", true);
  tag->setGenres({"Drama"});
  tag->setDuration(120);
  item.setProperty("key", "value");
  EXPECT_EQ(second->getTitle(), "Title");
  EXPECT_EQ(second->getPlot(), "Plot");
  EXPECT_EQ(second->getYear(), 2026);
  EXPECT_DOUBLE_EQ(second->getRating("test"), 8.5);
  EXPECT_EQ(second->getUniqueID("test"), "id");
  EXPECT_EQ(second->getGenres(), std::vector<XBMCAddon::String>{"Drama"});
  EXPECT_EQ(second->getDuration(), 120u);
  EXPECT_EQ(item.getProperty("key"), "value");
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

TEST_F(TestWindowGetControl, VideoTagPublicationRetiresBothParticipants)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item("", "", "", true);
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  std::unique_ptr<XBMCAddon::xbmc::InfoTagVideo> tag(item.getVideoInfoTag());
  ASSERT_EQ(tag->GetLanguageHook(), hook.get());
  tag->setTitle("before");
  auto native = item.GetItemForNativeUse();
  EXPECT_EQ(native->GetVideoInfoTag()->GetTitle(), "before");
  hook->opens = hook->closes = 0;
  tag->setTitle("after");
  item.setProperty("key", "published");
  EXPECT_EQ(native->GetVideoInfoTag()->GetTitle(), "after");
  native.reset();
  tag->setPlot("still published");
  EXPECT_EQ(hook->opens, 3u);
  EXPECT_EQ(hook->closes, 3u);
}

TEST_F(TestWindowGetControl, VideoTagSurvivesPrivateParentWrapper)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  auto item = std::make_unique<XBMCAddon::xbmcgui::ListItem>("", "", "", true);
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  std::unique_ptr<XBMCAddon::xbmc::InfoTagVideo> tag(item->getVideoInfoTag());
  ASSERT_EQ(tag->GetLanguageHook(), hook.get());
  tag->setTitle("before");
  item.reset();
  tag->setTitle("after");
  EXPECT_EQ(tag->getTitle(), "after");
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

TEST_F(TestWindowGetControl, VideoTagResolvesReplacementAfterNativePublication)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item("", "", "", true);
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  std::unique_ptr<XBMCAddon::xbmc::InfoTagVideo> tag(item.getVideoInfoTag());
  auto native = item.GetItemForNativeUse();
  CFileItem replacement;
  *native = replacement;
  ASSERT_FALSE(native->HasVideoInfoTag());
  tag->setTitle("replacement");
  ASSERT_TRUE(native->HasVideoInfoTag());
  EXPECT_EQ(native->GetVideoInfoTag()->GetTitle(), "replacement");
}

TEST_F(TestWindowGetControl, VideoTagUnknownOperationRetiresSharedPreparation)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::ListItem item("", "", "", true);
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  std::unique_ptr<XBMCAddon::xbmc::InfoTagVideo> tag(item.getVideoInfoTag());
  ASSERT_EQ(tag->GetLanguageHook(), hook.get());
  hook->opens = hook->closes = 0;
  tag->getPictureURL();
  item.setProperty("key", "retired");
  tag->setTitle("retired");
  EXPECT_EQ(hook->opens, 3u);
  EXPECT_EQ(hook->closes, 3u);
}

TEST_F(TestWindowGetControl, VideoTagBorrowedAndStandaloneKeepLegacyBoundary)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  auto native = std::make_shared<CFileItem>();
  XBMCAddon::xbmcgui::ListItem item(native);
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  std::unique_ptr<XBMCAddon::xbmc::InfoTagVideo> tag(item.getVideoInfoTag());
  XBMCAddon::LanguageHook::SetLanguageHook(hook.get());
  XBMCAddon::xbmc::InfoTagVideo standalone(true);
  ASSERT_EQ(tag->GetLanguageHook(), hook.get());
  ASSERT_EQ(standalone.GetLanguageHook(), hook.get());
  hook->opens = hook->closes = 0;
  tag->setTitle("borrowed");
  standalone.setTitle("standalone");
  EXPECT_EQ(native->GetVideoInfoTag()->GetTitle(), "borrowed");
  EXPECT_EQ(standalone.getTitle(), "standalone");
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->closes, 2u);
}

TEST_F(TestWindowGetControl, VideoTagPreparationRetirementWaitsForActiveAccess)
{
  XBMCAddon::ListItemPreparation preparation(true);
  auto access = preparation.Acquire(true);
  ASSERT_TRUE(access.owns_lock());
  std::promise<void> started;
  std::promise<void> retired;
  auto startedFuture = started.get_future();
  auto retiredFuture = retired.get_future();
  std::thread publisher([&] {
    started.set_value();
    preparation.Retire();
    retired.set_value();
  });
  startedFuture.wait();
  EXPECT_EQ(retiredFuture.wait_for(std::chrono::milliseconds(20)), std::future_status::timeout);
  access.unlock();
  publisher.join();
  EXPECT_EQ(retiredFuture.wait_for(std::chrono::seconds(0)), std::future_status::ready);
  EXPECT_FALSE(preparation.Acquire(true).owns_lock());
}

TEST_F(TestWindowGetControl, BorrowedPropertyMutationsAvoidLanguageTransitions)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);
  ASSERT_EQ(wrapper.GetLanguageHook(), hook.get());
  hook->opens = hook->closes = 0;
  wrapper.setProperty("MiXeD", "first");
  EXPECT_EQ(wrapper.getProperty("mixed"), "first");
  wrapper.setProperty("MIXED", "second");
  EXPECT_EQ(wrapper.getProperty("mixed"), "second");
  wrapper.clearProperty("mIxEd");
  EXPECT_EQ(wrapper.getProperty("mixed"), "");
  wrapper.setProperty("other", "value");
  wrapper.clearProperties();
  EXPECT_EQ(wrapper.getProperty("other"), "");
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

namespace
{
struct ScopedPropertyWakePort
{
  std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
  std::shared_ptr<CAppInboundProtocol> current{std::make_shared<CAppInboundProtocol>(g_application)};

  ScopedPropertyWakePort() { CServiceBroker::RegisterAppPort(current); }
  ~ScopedPropertyWakePort()
  {
    CServiceBroker::RegisterAppPort(std::move(previous));
    current->Close();
  }
};
} // namespace

TEST_F(TestWindowGetControl, BorrowedPropertyMutationsPublishOnlyChanges)
{
  ScopedPropertyWakePort port;
  XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);
  auto& signal = port.current->WorkAvailable();
  const auto generation = [&]
  { return signal.ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation; };
  const auto before = generation();
  wrapper.setProperty("key", "first");
  EXPECT_EQ(generation(), before + 1);
  wrapper.setProperty("KEY", "first");
  EXPECT_EQ(generation(), before + 1);
  wrapper.clearProperty("key");
  EXPECT_EQ(generation(), before + 2);
  wrapper.clearProperty("KEY");
  wrapper.clearProperty(nullptr);
  EXPECT_EQ(generation(), before + 2);
  // clearProperty stores an empty value, including when a key was absent.
  wrapper.clearProperty("absent");
  EXPECT_EQ(generation(), before + 3);
  wrapper.clearProperties();
  EXPECT_EQ(generation(), before + 4);
  wrapper.clearProperties();
  EXPECT_EQ(generation(), before + 4);
}

TEST_F(TestWindowGetControl, BorrowedPropertyMutationsDoNotWaitForGraphics)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::Window wrapper(WINDOW_ID);
  ASSERT_EQ(wrapper.GetLanguageHook(), hook.get());
  auto& graphics = CServiceBroker::GetWinSystem()->GetGfxContext();
  std::promise<void> ready;
  std::promise<void> release;
  auto readyFuture = ready.get_future();
  auto released = release.get_future();
  std::thread holder([&]
  {
    std::unique_lock lock(graphics);
    ready.set_value();
    released.wait_for(std::chrono::seconds(5));
  });
  readyFuture.wait();
  hook->opens = hook->closes = 0;
  EXPECT_NO_THROW({
    wrapper.setProperty("key", "value");
    EXPECT_EQ(wrapper.getProperty("key"), "value");
    wrapper.clearProperty("key");
    wrapper.clearProperties();
  });
  release.set_value();
  holder.join();
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

TEST_F(TestWindowGetControl, ContendedBorrowedPropertyMutationsUseExistingBoundary)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  constexpr int id = WINDOW_ID + 30;
  auto* native = new PropertyLockTestWindow(id);
  ASSERT_TRUE(manager.Add(native));
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::Window wrapper(id);
  ASSERT_EQ(wrapper.GetLanguageHook(), hook.get());
  const auto contend = [&](auto mutation)
  {
    std::promise<void> ready;
    std::promise<void> release;
    auto readyFuture = ready.get_future();
    auto released = release.get_future();
    std::thread holder([&] { native->HoldPropertyLock(ready, released); });
    readyFuture.wait();
    hook->opens = hook->closes = 0;
    hook->onOpen = [&] { release.set_value(); };
    EXPECT_NO_THROW(mutation());
    holder.join();
    hook->onOpen = {};
    EXPECT_EQ(hook->opens, 1u);
    EXPECT_EQ(hook->closes, 1u);
  };
  contend([&] { wrapper.setProperty("key", "value"); });
  EXPECT_EQ(wrapper.getProperty("key"), "value");
  contend([&] { wrapper.clearProperty("key"); });
  EXPECT_EQ(wrapper.getProperty("key"), "");
  wrapper.setProperty("other", "value");
  contend([&] { wrapper.clearProperties(); });
  EXPECT_EQ(wrapper.getProperty("other"), "");
  manager.Remove(id);
}

TEST_F(TestWindowGetControl, BorrowedPropertyMutationsRejectReplacedRegistration)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  constexpr int id = WINDOW_ID + 31;
  auto destroyedOn = std::make_shared<std::thread::id>();
  ASSERT_TRUE(manager.Add(new DestructionProbeWindow(id, destroyedOn)));
  XBMCAddon::xbmcgui::Window old(id);
  old.setProperty("key", "old");
  manager.Remove(id);
  EXPECT_EQ(*destroyedOn, std::this_thread::get_id());
  EXPECT_THROW(old.setProperty("key", "stale"), XBMCAddon::xbmcgui::WindowException);
  EXPECT_THROW(old.clearProperty("key"), XBMCAddon::xbmcgui::WindowException);
  EXPECT_THROW(old.clearProperties(), XBMCAddon::xbmcgui::WindowException);
  ASSERT_TRUE(manager.Add(new CGUIWindow(id, "")));
  XBMCAddon::xbmcgui::Window replacement(id);
  replacement.setProperty("key", "replacement");
  EXPECT_THROW(old.setProperty("key", "stale"), XBMCAddon::xbmcgui::WindowException);
  EXPECT_THROW(old.clearProperty("key"), XBMCAddon::xbmcgui::WindowException);
  EXPECT_THROW(old.clearProperties(), XBMCAddon::xbmcgui::WindowException);
  EXPECT_EQ(replacement.getProperty("key"), "replacement");
  manager.Remove(id);
}

TEST_F(TestWindowGetControl, ContendedBorrowedPropertyMutationRejectsReplacement)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  constexpr int id = WINDOW_ID + 32;
  auto* native = new PropertyLockTestWindow(id);
  ASSERT_TRUE(manager.Add(native));
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  XBMCAddon::xbmcgui::Window wrapper(id);
  ASSERT_EQ(wrapper.GetLanguageHook(), hook.get());
  std::promise<void> ready;
  std::promise<void> release;
  auto readyFuture = ready.get_future();
  auto released = release.get_future();
  std::thread holder([&] { native->HoldPropertyLock(ready, released); });
  readyFuture.wait();
  hook->opens = hook->closes = 0;
  // Replace the registration exactly when contention opens the language
  // boundary, before the original graphics-locked fallback can resolve it.
  hook->onOpen = [&]
  {
    release.set_value();
    holder.join();
    manager.Remove(id);
    auto* replacement = new CGUIWindow(id, "");
    replacement->SetProperty("key", "replacement");
    EXPECT_TRUE(manager.Add(replacement));
  };
  EXPECT_THROW(wrapper.setProperty("key", "stale"), XBMCAddon::xbmcgui::WindowException);
  hook->onOpen = {};
  if (holder.joinable())
  {
    release.set_value();
    holder.join();
  }
  EXPECT_EQ(hook->opens, 1u);
  EXPECT_EQ(hook->closes, 1u);
  EXPECT_EQ(manager.GetWindow(id)->GetProperty("key").asString(), "replacement");
  manager.Remove(id);
}


TEST_F(TestWindowGetControl, UncontendedWindowIdObservationsAvoidLanguageTransitions)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  EXPECT_EQ(XBMCAddon::LanguageHook::GetLanguageHook(), hook.get());
  EXPECT_EQ(XBMCAddon::xbmcgui::getCurrentWindowId(), manager.GetActiveWindow());
  EXPECT_EQ(XBMCAddon::xbmcgui::getCurrentWindowDialogId(), WINDOW_INVALID);
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

TEST_F(TestWindowGetControl, WindowDialogObservationPreservesModalOrdering)
{
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  constexpr int firstId = WINDOW_ID + 40;
  constexpr int secondId = WINDOW_ID + 41;
  constexpr int modelessId = WINDOW_ID + 42;
  auto* first = new CGUIDialog(firstId, "");
  auto* second = new CGUIDialog(secondId, "");
  auto* modeless = new CGUIDialog(modelessId, "", DialogModalityType::MODELESS);
  ASSERT_TRUE(manager.Add(first));
  ASSERT_TRUE(manager.Add(second));
  ASSERT_TRUE(manager.Add(modeless));
  manager.RegisterDialog(first);
  manager.RegisterDialog(second);
  manager.RegisterDialog(modeless);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  EXPECT_EQ(XBMCAddon::xbmcgui::getCurrentWindowDialogId(), secondId);
  manager.RemoveDialog(secondId);
  EXPECT_EQ(XBMCAddon::xbmcgui::getCurrentWindowDialogId(), firstId);
  manager.RemoveDialog(firstId);
  EXPECT_EQ(XBMCAddon::xbmcgui::getCurrentWindowDialogId(), WINDOW_INVALID);
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
  manager.Remove(modelessId);
  manager.Remove(secondId);
  manager.Remove(firstId);
}

TEST_F(TestWindowGetControl, ContendedWindowIdObservationsPreserveLanguageBoundary)
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  using Query = long (*)();
  const Query queries[] = {XBMCAddon::xbmcgui::getCurrentWindowId,
                           XBMCAddon::xbmcgui::getCurrentWindowDialogId};
  const long expected[] = {manager.GetActiveWindow(), manager.GetTopmostModalDialog()};
  for (unsigned int i = 0; i < 2; ++i)
  {
    std::promise<void> ready;
    std::promise<void> release;
    auto readyFuture = ready.get_future();
    auto released = release.get_future();
    std::thread holder([&]
    {
      std::unique_lock lock(gfx);
      ready.set_value();
      // A bounded wait prevents a broken fast path from hanging the test.
      released.wait_for(std::chrono::seconds(2));
    });
    readyFuture.wait();
    hook->opens = hook->closes = 0;
    bool signalled = false;
    hook->onOpen = [&]
    {
      release.set_value();
      signalled = true;
    };
    EXPECT_EQ(queries[i](), expected[i]);
    hook->onOpen = {};
    if (!signalled)
      release.set_value();
    holder.join();
    EXPECT_EQ(hook->opens, 1u);
    EXPECT_EQ(hook->closes, 1u);
  }
}


TEST_F(TestWindowGetControl, UncontendedWindowConditionsAvoidLanguageTransitions)
{
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(fullscreenvideo)"));
  auto* dialog = new CGUIDialog(WINDOW_ID + 50, "");
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  info.ResetCache();
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  manager.RemoveDialog(WINDOW_ID + 50);
  manager.Remove(WINDOW_ID + 50);
  auto* visible = new CGUIDialog(WINDOW_FULLSCREEN_VIDEO, "", DialogModalityType::MODELESS);
  ASSERT_TRUE(manager.Add(visible));
  manager.RegisterDialog(visible);
  info.ResetCache();
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(fullscreenvideo)"));
  manager.RemoveDialog(WINDOW_FULLSCREEN_VIDEO);
  manager.Remove(WINDOW_FULLSCREEN_VIDEO);
  info.ResetCache();
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(fullscreenvideo)"));
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("system.hasactivemodaldialog"));
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
}

TEST_F(TestWindowGetControl, WindowConditionPreservesClosingDialogAndRefresh)
{
  class ClosingDialog : public CGUIDialog
  {
  public:
    ClosingDialog(int id) : CGUIDialog(id, "") {}
    void SetClosing(bool closing)
    {
      SetWindowAnimationsEnabled(true);
      SetWindowClosing(closing);
    }
  };
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  constexpr int id = WINDOW_ID + 51;
  auto* dialog = new ClosingDialog(id);
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  info.ResetCache();
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  dialog->SetClosing(true);
  // The direct observation follows the producer, even within a skin refresh epoch.
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  EXPECT_TRUE(manager.IsWindowVisible(id));
  info.ResetCache();
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  dialog->SetClosing(false);
  info.ResetCache();
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
  manager.RemoveDialog(id);
  manager.Remove(id);
}

TEST_F(TestWindowGetControl, UnknownWindowConditionsRetainLanguageBoundary)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("true"));
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog + true"));
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(MyVideoNav.xml)"));
  EXPECT_EQ(hook->opens, 3u);
  EXPECT_EQ(hook->closes, 3u);
}

TEST_F(TestWindowGetControl, WindowConditionPreservesExternalProviderPrecedence)
{
  using namespace KODI::GUILIB::GUIINFO;
  class ExternalProvider : public CGUIControlsGUIInfo
  {
  public:
    bool GetBool(bool& value, const CGUIListItem*, int, const CGUIInfo& info) const override
    {
      if (info.GetInfo() != SYSTEM_HAS_ACTIVE_MODAL_DIALOG)
        return false;
      value = true;
      return true;
    }
  } provider;
  auto& info = CServiceBroker::GetGUI()->GetInfoManager();
  info.RegisterInfoProvider(&provider);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  EXPECT_EQ(hook->opens, 1u);
  EXPECT_EQ(hook->closes, 1u);
  info.UnregisterInfoProvider(&provider);
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  EXPECT_EQ(hook->opens, 1u);
  EXPECT_EQ(hook->closes, 1u);
}

TEST_F(TestWindowGetControl, ContendedWindowConditionRetainsLanguageBoundary)
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  class ExternalDialog : public CGUIWindow
  {
  public:
    ExternalDialog() : CGUIWindow(WINDOW_ID + 56, "") {}
    bool IsDialog() const override { return true; }
    bool IsModalDialog() const override { return true; }
  };
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* dialog = new ExternalDialog;
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  for (const bool frameContention : {false, true})
  {
    std::promise<void> ready;
    std::promise<void> release;
    auto released = release.get_future();
    std::thread holder([&]
    {
      if (frameContention)
      {
        g_application.LockFrameMoveGuard(true);
        ready.set_value();
        released.wait_for(std::chrono::seconds(2));
        g_application.UnlockFrameMoveGuard();
      }
      else
      {
        std::unique_lock lock(gfx);
        ready.set_value();
        released.wait_for(std::chrono::seconds(2));
      }
    });
    ready.get_future().wait();
    hook->opens = hook->closes = 0;
    bool signalled = false;
    hook->onOpen = [&]
    {
      release.set_value();
      signalled = true;
    };
    EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
    hook->onOpen = {};
    if (!signalled)
      release.set_value();
    holder.join();
    EXPECT_EQ(hook->opens, 1u);
    EXPECT_EQ(hook->closes, 1u);
    EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
    EXPECT_EQ(hook->opens, 1u);
    EXPECT_EQ(hook->closes, 1u);
  }
  manager.RemoveDialog(WINDOW_ID + 56);
  manager.Remove(WINDOW_ID + 56);
}


TEST_F(TestWindowGetControl, PublishedWindowConditionsDoNotAcquireOwnerGuards)
{
  auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* dialog = new CGUIDialog(WINDOW_DIALOG_OK, "");
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  for (const bool frameContention : {false, true})
  {
    std::promise<void> ready;
    std::promise<void> release;
    auto released = release.get_future();
    bool watchdogExpired = false;
    std::thread holder([&]
    {
      if (frameContention)
      {
        g_application.LockFrameMoveGuard(true);
        ready.set_value();
        watchdogExpired = released.wait_for(std::chrono::seconds(5)) != std::future_status::ready;
        g_application.UnlockFrameMoveGuard();
      }
      else
      {
        std::unique_lock lock(gfx);
        ready.set_value();
        watchdogExpired = released.wait_for(std::chrono::seconds(5)) != std::future_status::ready;
      }
    });
    ready.get_future().wait();
    hook->opens = hook->closes = 0;
    bool signalled = false;
    hook->onOpen = [&]
    {
      if (!signalled)
        release.set_value();
      signalled = true;
    };
    EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
    EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(okdialog)"));
    EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(fullscreenvideo)"));
    hook->onOpen = {};
    if (!signalled)
      release.set_value();
    holder.join();
    EXPECT_FALSE(watchdogExpired);
    EXPECT_EQ(hook->opens, 0u);
    EXPECT_EQ(hook->closes, 0u);
    EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
    EXPECT_EQ(hook->opens, 0u);
    EXPECT_EQ(hook->closes, 0u);
  }
  manager.RemoveDialog(WINDOW_DIALOG_OK);
  manager.Remove(WINDOW_DIALOG_OK);
}


TEST_F(TestWindowGetControl, PublishedWindowVisibilityPreservesClosingAndReplacement)
{
  class ClosingDialog : public CGUIDialog
  {
  public:
    ClosingDialog() : CGUIDialog(WINDOW_DIALOG_OK, "") {}
    using CGUIWindow::SetWindowClosing;
  };
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* dialog = new ClosingDialog;
  ASSERT_TRUE(manager.Add(dialog));
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(okdialog)"));
  manager.RegisterDialog(dialog);
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(okdialog)"));
  dialog->SetWindowClosing(true);
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(okdialog)"));
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  manager.Remove(WINDOW_DIALOG_OK);
  auto* replacement = new ClosingDialog;
  ASSERT_TRUE(manager.Add(replacement));
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(okdialog)"));
  manager.RegisterDialog(replacement);
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(okdialog)"));
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  manager.RemoveDialog(WINDOW_DIALOG_OK);
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Window.IsVisible(okdialog)"));
  manager.Remove(WINDOW_DIALOG_OK);
}

TEST_F(TestWindowGetControl, PublishedModalStateTracksModalityAndAnimationEnablement)
{
  class Slider : public CGUIDialogSlider
  {
  public:
    using CGUIWindow::SetWindowClosing;
    using CGUIWindow::SetWindowAnimationsEnabled;
  };
  auto& manager = CServiceBroker::GetGUI()->GetWindowManager();
  auto* dialog = new Slider;
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  const auto check = [&](bool expected)
  {
    EXPECT_EQ(manager.HasModalDialog(true), expected);
    EXPECT_EQ(manager.ObserveActiveModalDialog(), std::optional<bool>{expected});
    EXPECT_EQ(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"), expected);
  };
  check(true);
  dialog->SetWindowClosing(true);
  check(false);
  dialog->SetWindowAnimationsEnabled(false);
  check(true);
  dialog->SetModalityType(DialogModalityType::MODELESS);
  check(false);
  dialog->SetModalityType(DialogModalityType::MODAL);
  check(true);
  dialog->SetWindowAnimationsEnabled(true);
  check(false);
  dialog->SetWindowClosing(false);
  check(true);
  manager.RemoveDialog(WINDOW_DIALOG_SLIDER);
  check(false);
  manager.Remove(WINDOW_DIALOG_SLIDER);
}

TEST_F(TestWindowGetControl, PublishedModalStateDeclinesUnqualifiedDialog)
{
  class ExternalDialog : public CGUIWindow
  {
  public:
    ExternalDialog() : CGUIWindow(WINDOW_ID + 55, "") {}
    bool IsDialog() const override { return true; }
    bool IsModalDialog() const override { return true; }
  };
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  auto* dialog = new ExternalDialog;
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  EXPECT_FALSE(manager.ObserveActiveModalDialog().has_value());
  EXPECT_FALSE(CServiceBroker::TryObserveGUIWindowCondition(
      "System.HasActiveModalDialog").has_value());
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("System.HasActiveModalDialog"));
  manager.RemoveDialog(WINDOW_ID + 55);
  manager.Remove(WINDOW_ID + 55);
  EXPECT_EQ(manager.ObserveActiveModalDialog(), std::optional<bool>{false});
}

TEST_F(TestWindowGetControl, PublishedWindowConditionRevokedOnGUIUnregistration)
{
  auto* gui = CServiceBroker::GetGUI();
  ASSERT_TRUE(gui);
  EXPECT_EQ(CServiceBroker::TryObserveGUIWindowCondition("System.HasActiveModalDialog"),
            std::optional<bool>{false});
  CServiceBroker::UnregisterGUI();
  EXPECT_FALSE(CServiceBroker::TryObserveGUIWindowCondition(
      "Window.IsVisible(okdialog)").has_value());
  CServiceBroker::RegisterGUI(gui);
  EXPECT_EQ(CServiceBroker::TryObserveGUIWindowCondition("Window.IsVisible(okdialog)"),
            std::optional<bool>{false});
}

TEST_F(TestWindowGetControl, UncontendedContainerConditionAvoidsLanguageTransitions)
{
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  constexpr int id = WINDOW_ID + 60;
  constexpr int controlId = 55;
  auto* dialog = new CGUIDialog(id, "");
  auto* control = new CGUIListContainer(id, controlId, 0, 0, 100, 100, VERTICAL,
                                        CScroller{}, 0);
  dialog->AddControl(control);
  control->SetFocus(true);
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  gui.GetInfoManager().ResetCache();
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Container.IsUpdating"));
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
  manager.RemoveDialog(id);
  manager.Remove(id);
}

class CContainerUpdatingTestAccess
{
public:
  static void Install(CGUIBaseContainer& container, std::unique_ptr<IListProvider> provider)
  {
    // Build the fixture without starting a directory job or subscribing to services.
    container.m_listProvider = std::move(provider);
  }
  static void SeedPvrRoute(CDirectoryProvider& provider)
  {
    std::unique_lock lock(*provider.m_section);
    provider.m_currentUrl = "pvr://channels/";
  }
  static CCriticalSection& Section(CDirectoryProvider& provider, bool subscription)
  {
    return subscription ? provider.m_subscriptionSection : *provider.m_section;
  }
  static std::chrono::milliseconds DirectoryRefreshDelay(
      std::chrono::steady_clock::time_point lastStart,
      std::chrono::steady_clock::time_point now)
  {
    return CDirectoryProvider::RefreshDelay(lastStart, now);
  }
  static bool SeedPendingRefresh(CDirectoryProvider& provider,
                                 std::chrono::steady_clock::time_point lastStart)
  {
    std::unique_lock lock(*provider.m_section);
    provider.m_jobPending = true;
    provider.m_lastJobStartedAt = lastStart;
    // Model an earlier timer lifetime that has not retired yet.
    return provider.ArmRefreshTimerLocked(std::chrono::hours(1));
  }
  static void ObservePendingRefresh(CDirectoryProvider& provider,
                                    std::chrono::steady_clock::time_point now)
  {
    std::unique_lock lock(*provider.m_section);
    provider.ObservePendingRefreshLocked(now);
  }
  static void DeliverTimeout(CDirectoryProvider& provider)
  {
    std::unique_lock lock(*provider.m_section);
    provider.OnTimeout(provider.m_refreshTimerGeneration);
  }
  static std::uint64_t RefreshTimerGeneration(CDirectoryProvider& provider)
  {
    std::unique_lock lock(*provider.m_section);
    return provider.m_refreshTimerGeneration;
  }
  static bool HasArmedRefreshTimer(CDirectoryProvider& provider)
  {
    std::unique_lock lock(*provider.m_section);
    return provider.m_nextJobTimer && provider.m_nextJobTimer->IsRunning();
  }
  static void DeliverRetiredTimeoutAtDueDeadline(CDirectoryProvider& provider,
                                                std::uint64_t generation)
  {
    std::unique_lock lock(*provider.m_section);
    const auto start = provider.m_lastJobStartedAt;
    provider.m_lastJobStartedAt = std::chrono::steady_clock::now() - std::chrono::seconds(2);
    provider.OnTimeout(generation);
    provider.m_lastJobStartedAt = start;
  }
  static void ConfigureEventState(CDirectoryProvider& provider, bool completed)
  {
    std::unique_lock lock(*provider.m_section);
    provider.m_currentSort.sortBy = SortBy::NONE;
    provider.m_itemTypes = {InfoTagType::VIDEO};
    provider.m_updateState = CDirectoryProvider::UpdateState::OK;
    provider.m_completedResult.reset();
    if (completed)
      provider.m_completedResult.emplace();
  }
  static void StageResult(CDirectoryProvider& provider,
                          const std::vector<CGUIStaticItemPtr>& rows,
                          const std::string& target,
                          bool shared)
  {
    std::unique_lock lock(*provider.m_section);
    // Empty XML input: do not change the configured sort during Update().
    provider.m_currentSort.sortBy = SortBy::NONE;
    provider.m_currentSort.sortOrder = SortOrder::ASCENDING;
    provider.StageCompletedResultLocked(provider.m_configurationGeneration, rows, target, shared);
  }
  static std::uint64_t ConfigurationGeneration(CDirectoryProvider& provider)
  {
    std::unique_lock lock(*provider.m_section);
    return provider.m_configurationGeneration;
  }
  static void SetRequestLabels(CDirectoryProvider& provider)
  {
    provider.m_target.SetLabel("new-target", "", provider.GetParentId());
    provider.m_limit.SetLabel("2", "", provider.GetParentId());
  }
  static bool StageForConfiguration(CDirectoryProvider& provider,
                                    std::uint64_t generation,
                                    const std::vector<CGUIStaticItemPtr>& rows)
  {
    std::unique_lock lock(*provider.m_section);
    return provider.StageCompletedResultLocked(generation, rows, "result-target", false);
  }
  static std::string Target(const CDirectoryProvider& provider, const CFileItem& item)
  {
    return provider.GetTarget(item);
  }
  static std::shared_ptr<IJobCallback> AdmitRequest(CDirectoryProvider& provider, unsigned int id)
  {
    std::unique_lock lock(*provider.m_section);
    auto registration = provider.CreateJobCallback();
    provider.m_jobID = id;
    return registration;
  }
};

TEST_F(TestWindowGetControl, IndexedDirectoryConsumersRequirePublishedObservation)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  using namespace KODI::GUILIB::GUIINFO;
  ScopedPropertyWakePort port;
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  constexpr int id = WINDOW_ID + 64;
  constexpr int controlId = 55;
  auto* dialog = new CGUIDialog(id, "");
  auto* control = new CGUIListContainer(id, controlId, 0, 0, 100, 100, VERTICAL, CScroller{}, 0);
  TiXmlElement content("content");
  auto provider = std::make_unique<CDirectoryProvider>(&content, id);
  auto* directory = provider.get();
  CContainerUpdatingTestAccess::Install(*control, std::move(provider));
  dialog->AddControl(control);
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  struct Cleanup
  {
    CGUIWindowManager& manager;
    int id;
    ~Cleanup() { manager.RemoveDialog(id); manager.Remove(id); }
  } cleanup{manager, id};

  auto updating = info.Register("Container(55).IsUpdating", 0);
  auto count = info.Register("Integer.IsGreater(Container(55).NumItems,0)", 0);
  ASSERT_TRUE(updating);
  ASSERT_TRUE(count);
  auto check = [&](const INFO::InfoPtr& expression, bool value, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(0), value);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto generation = [&]()
  { return port.current->WorkAvailable().ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation; };
  check(updating, false, true);
  check(count, false, true);
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    std::string value;
    ASSERT_TRUE(info.GetInfoProviders().GetLabel(value, nullptr, 0,
        CGUIInfo(CONTAINER_NUM_ITEMS, controlId), nullptr));
    EXPECT_EQ(value, "0");
    EXPECT_TRUE(scope.GetObservation().informationDependenciesComplete);
  }

  const auto beforeInvalidation = generation();
  ASSERT_TRUE(directory->OnEventPublished());
  EXPECT_GT(generation(), beforeInvalidation);
  check(updating, true, true);
  const auto beforeUpdate = generation();
  // Empty URL consumes invalidation without a job or row replacement.
  EXPECT_FALSE(directory->Update(false));
  EXPECT_GT(generation(), beforeUpdate);
  check(updating, false, true);

  constexpr unsigned int jobId = 0xfffffff7u;
  auto retired = CContainerUpdatingTestAccess::AdmitRequest(*directory, jobId);
  directory->Reset();
  auto current = CContainerUpdatingTestAccess::AdmitRequest(*directory, jobId);
  check(updating, true, true);
  const auto beforeCompletion = generation();
  retired->OnJobComplete(jobId, false, nullptr);
  EXPECT_EQ(generation(), beforeCompletion);
  check(updating, true, true);
  std::thread worker([current]() { current->OnJobComplete(jobId, false, nullptr); });
  worker.join();
  EXPECT_GT(generation(), beforeCompletion);
  check(updating, false, true);

  // A contended observation must decline without waiting or claiming authority.
  std::promise<void> ready, release;
  auto released = release.get_future();
  std::thread holder([&]()
  {
    std::unique_lock lock(CContainerUpdatingTestAccess::Section(*directory, true));
    ready.set_value();
    released.wait();
  });
  ready.get_future().wait();
  {
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_FALSE(info.GetInfoProviders().GetGUIControlsInfoProvider()
        .TryObserveIndexedContainerUpdating(0, CGUIInfo(CONTAINER_ISUPDATING, controlId)).has_value());
  }
  release.set_value();
  holder.join();

  CContainerUpdatingTestAccess::SeedPvrRoute(*directory);
  check(updating, false, false);
  directory->Reset();
  auto* duplicate = new CGUIListContainer(id, controlId, 0, 0, 100, 100, VERTICAL, CScroller{}, 0);
  dialog->AddControl(duplicate);
  check(updating, false, false);
  check(count, false, false);
  ASSERT_TRUE(dialog->RemoveControl(duplicate));
  delete duplicate;
  check(updating, false, true);
  check(count, false, true);
}

TEST_F(TestWindowGetControl, DirectoryCompletionRequiresCurrentRegistrationAndJobId)
{
  TiXmlElement content("content");
  CDirectoryProvider provider(&content, WINDOW_ID);
  constexpr unsigned int id = 0xfffffff0u;
  auto retired = CContainerUpdatingTestAccess::AdmitRequest(provider, id);
  EXPECT_TRUE(provider.IsUpdating());
  provider.Reset();
  EXPECT_FALSE(provider.IsUpdating());

  // A replacement may attach to the same shared job ID, but its registration is distinct.
  auto current = CContainerUpdatingTestAccess::AdmitRequest(provider, id);
  retired->OnJobComplete(id, false, nullptr);
  EXPECT_TRUE(provider.IsUpdating());
  current->OnJobComplete(id + 1, false, nullptr);
  EXPECT_TRUE(provider.IsUpdating());
  current->OnJobComplete(id, false, nullptr);
  EXPECT_FALSE(provider.IsUpdating());

  auto replacement = CContainerUpdatingTestAccess::AdmitRequest(provider, id);
  current->OnJobComplete(id, false, nullptr);
  EXPECT_TRUE(provider.IsUpdating());
  replacement->OnJobComplete(id, false, nullptr);
  EXPECT_FALSE(provider.IsUpdating());
}

TEST_F(TestWindowGetControl, DirectoryAcceptedCompletionPublishesWorkerWake)
{
  ScopedPropertyWakePort port;
  TiXmlElement content("content");
  CDirectoryProvider provider(&content, WINDOW_ID);
  constexpr unsigned int id = 0xfffffff2u;
  auto retired = CContainerUpdatingTestAccess::AdmitRequest(provider, id);
  provider.Reset();
  auto current = CContainerUpdatingTestAccess::AdmitRequest(provider, id);
  auto& signal = port.current->WorkAvailable();
  const auto generation = [&]
  { return signal.ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation; };
  const auto before = generation();

  retired->OnJobComplete(id, false, nullptr);
  current->OnJobComplete(id + 1, false, nullptr);
  EXPECT_EQ(generation(), before);
  EXPECT_TRUE(provider.IsUpdating());

  // A failed accepted job still changes the observable updating state. It
  // must wake the owner without requiring another provider traversal.
  std::thread worker([current]() { current->OnJobComplete(id, false, nullptr); });
  worker.join();
  EXPECT_FALSE(provider.IsUpdating());
  EXPECT_EQ(generation(), before + 1);

  current->OnJobComplete(id, false, nullptr);
  EXPECT_EQ(generation(), before + 1);
}

TEST_F(TestWindowGetControl, DirectoryRefreshRateLimitUsesMonotonicDeadline)
{
  using namespace std::chrono_literals;
  const auto start = std::chrono::steady_clock::time_point{} + 10s;
  const auto delay = [&](auto elapsed)
  { return CContainerUpdatingTestAccess::DirectoryRefreshDelay(start, start + elapsed); };

  EXPECT_EQ(delay(0ms), 1000ms);
  EXPECT_EQ(delay(250ms), 750ms);
  EXPECT_EQ(delay(999ms), 1ms);
  EXPECT_EQ(delay(999500us), 1ms);
  EXPECT_EQ(delay(1s), 0ms);
  EXPECT_EQ(delay(2s), 0ms);
}

TEST_F(TestWindowGetControl, DirectoryPendingRefreshRetainsDeadlineAfterTimerRejection)
{
  using namespace std::chrono_literals;
  ScopedPropertyWakePort port;
  TiXmlElement content("content");
  CDirectoryProvider provider(&content, WINDOW_ID);
  constexpr unsigned int id = 0xfffffff3u;
  auto current = CContainerUpdatingTestAccess::AdmitRequest(provider, id);
  // Synthetic future start keeps this test independent of host scheduling.
  const auto start = std::chrono::steady_clock::now() + 1h;
  ASSERT_TRUE(CContainerUpdatingTestAccess::SeedPendingRefresh(provider, start));

  // An active job owns the request; no separate refresh deadline is admitted.
  {
    KODI::GUILIB::GUIProcessingObservationScope scope;
    CContainerUpdatingTestAccess::ObservePendingRefresh(provider, start);
    EXPECT_FALSE(scope.GetObservation().earliestDeadline.has_value());
  }

  // The accepted completion replaces the previous running timer.
  current->OnJobComplete(id, false, nullptr);
  EXPECT_TRUE(provider.IsUpdating());
  const auto before = port.current->WorkAvailable()
                          .ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation;

  // An early timeout must not admit the new request or publish a wake.
  CContainerUpdatingTestAccess::DeliverTimeout(provider);
  EXPECT_TRUE(provider.IsUpdating());
  EXPECT_EQ(port.current->WorkAvailable()
                .ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation, before);
  {
    KODI::GUILIB::GUIProcessingObservationScope scope;
    CContainerUpdatingTestAccess::ObservePendingRefresh(provider, start + 999ms);
    EXPECT_EQ(scope.GetObservation().earliestDeadline,
              std::optional<std::chrono::steady_clock::time_point>{start + 1s});
  }

  provider.Reset();
  const auto afterReset = port.current->WorkAvailable()
                              .ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation;
  EXPECT_EQ(afterReset, before + 1);
  CContainerUpdatingTestAccess::DeliverTimeout(provider);
  EXPECT_FALSE(provider.IsUpdating());
  {
    KODI::GUILIB::GUIProcessingObservationScope scope;
    CContainerUpdatingTestAccess::ObservePendingRefresh(provider, start + 1s);
    EXPECT_FALSE(scope.GetObservation().earliestDeadline.has_value());
  }
  EXPECT_EQ(port.current->WorkAvailable()
                .ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation, afterReset);
}

TEST_F(TestWindowGetControl, DirectoryHiddenRefreshReplacesRunningTimerAuthority)
{
  using namespace std::chrono_literals;
  ScopedPropertyWakePort port;
  TiXmlElement content("content");
  CDirectoryProvider provider(&content, WINDOW_ID);
  constexpr unsigned int id = 0xfffffff4u;
  auto current = CContainerUpdatingTestAccess::AdmitRequest(provider, id);
  const auto start = std::chrono::steady_clock::now() + 1h;
  ASSERT_TRUE(CContainerUpdatingTestAccess::SeedPendingRefresh(provider, start));
  ASSERT_TRUE(CContainerUpdatingTestAccess::HasArmedRefreshTimer(provider));
  const auto retired = CContainerUpdatingTestAccess::RefreshTimerGeneration(provider);

  // Completion must arm a new lifetime without requiring a provider traversal
  // or waiting for the previous timer to retire.
  current->OnJobComplete(id, false, nullptr);
  ASSERT_TRUE(provider.IsUpdating());
  EXPECT_TRUE(CContainerUpdatingTestAccess::HasArmedRefreshTimer(provider));
  EXPECT_NE(CContainerUpdatingTestAccess::RefreshTimerGeneration(provider), retired);
  const auto before = port.current->WorkAvailable()
                          .ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation;

  // Even a due replacement cannot be consumed by a retired timer callback.
  CContainerUpdatingTestAccess::DeliverRetiredTimeoutAtDueDeadline(provider, retired);
  EXPECT_TRUE(provider.IsUpdating());
  EXPECT_TRUE(CContainerUpdatingTestAccess::HasArmedRefreshTimer(provider));
  EXPECT_EQ(port.current->WorkAvailable()
                .ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation, before);
  provider.Reset();
  EXPECT_FALSE(CContainerUpdatingTestAccess::HasArmedRefreshTimer(provider));
  EXPECT_FALSE(provider.IsUpdating());
}

TEST_F(TestWindowGetControl, DirectoryInvalidationPublishesEffectiveWorkerWake)
{
  ScopedPropertyWakePort port;
  TiXmlElement content("content");
  CDirectoryProvider provider(&content, WINDOW_ID);
  CContainerUpdatingTestAccess::ConfigureEventState(provider, false);
  auto& signal = port.current->WorkAvailable();
  const auto generation = [&]
  { return signal.ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation; };
  const auto before = generation();
  using Topic = ISubscriberCallback::Topic;

  // Library topics are relevance probes, not invalidations. Preserve their
  // existing return contract for both matching and nonmatching item types.
  EXPECT_FALSE(provider.OnEventPublished(Topic::VIDEO_LIBRARY));
  EXPECT_TRUE(provider.OnEventPublished(Topic::AUDIO_LIBRARY));
  EXPECT_FALSE(provider.IsUpdating());
  EXPECT_EQ(generation(), before);

  std::thread worker([&provider]()
  {
    provider.OnEventPublished(Topic::UNSPECIFIED);
    provider.OnEventPublished(Topic::UNSPECIFIED);
  });
  worker.join();
  EXPECT_TRUE(provider.IsUpdating());
  EXPECT_EQ(generation(), before + 1);
  EXPECT_TRUE(provider.OnEventPublished(Topic::PLAYER));
  EXPECT_EQ(generation(), before + 1);

  // A new invalidation must also publish with a completed result pending, even when the
  // observable pending boolean was already true.
  CContainerUpdatingTestAccess::ConfigureEventState(provider, true);
  EXPECT_TRUE(provider.IsUpdating());
  EXPECT_TRUE(provider.OnEventPublished(Topic::PLAYER));
  EXPECT_EQ(generation(), before + 2);
  EXPECT_TRUE(provider.OnEventPublished(Topic::UNSPECIFIED));
  EXPECT_EQ(generation(), before + 2);
}

TEST_F(TestWindowGetControl, DirectoryCompletedRowsRequireOwnerAdoption)
{
  TiXmlElement content("content");
  CDirectoryProvider provider(&content, WINDOW_ID);
  CFileItem firstItem;
  firstItem.SetLabel("first");
  auto first = std::make_shared<CGUIStaticItem>(firstItem);
  CFileItem secondItem;
  secondItem.SetLabel("second");
  auto second = std::make_shared<CGUIStaticItem>(secondItem);
  std::vector<std::shared_ptr<CGUIListItem>> rows;

  CContainerUpdatingTestAccess::StageResult(provider, {first}, "first-target", false);
  EXPECT_TRUE(provider.IsUpdating());
  provider.Fetch(rows);
  EXPECT_TRUE(rows.empty());
  ASSERT_TRUE(provider.Update(false));
  EXPECT_FALSE(provider.IsUpdating());

  // Model a new worker result arriving between the owner's Update and Fetch.
  std::thread worker([&]()
  {
    CContainerUpdatingTestAccess::StageResult(provider, {second}, "second-target", true);
  });
  worker.join();
  provider.Fetch(rows);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows.front(), first);
  EXPECT_EQ(CContainerUpdatingTestAccess::Target(provider, *first), "first-target");
  EXPECT_TRUE(provider.IsUpdating());

  ASSERT_TRUE(provider.Update(false));
  provider.Fetch(rows);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_NE(rows.front().get(), second.get());
  EXPECT_EQ(rows.front()->GetLabel(), "second");
  EXPECT_EQ(CContainerUpdatingTestAccess::Target(provider, *second), "second-target");
  EXPECT_FALSE(provider.Update(false));

  // An empty successful result is still a result and must replace the list.
  CContainerUpdatingTestAccess::StageResult(provider, {}, "empty-target", false);
  ASSERT_TRUE(provider.Update(false));
  provider.Fetch(rows);
  EXPECT_TRUE(rows.empty());
  EXPECT_FALSE(provider.IsUpdating());

  CContainerUpdatingTestAccess::StageResult(provider, {first}, "retired", false);
  provider.Reset();
  provider.Fetch(rows);
  EXPECT_TRUE(rows.empty());
  EXPECT_FALSE(provider.IsUpdating());
}

TEST_F(TestWindowGetControl, PopulatedDirectoryCountAndDatabaseTypeRequirePublishedRows)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  ScopedPropertyWakePort port;
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  constexpr int id = WINDOW_ID + 65;
  auto* window = new CGUIWindow(id, "");
  auto* control = new CGUIListContainer(id, 55, 0, 0, 100, 100, VERTICAL, CScroller{}, 0);
  window->AddControl(control);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    int id;
    ~Cleanup() { manager.Remove(id); }
  } cleanup{manager, id};
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  control->LoadLayout(layout.RootElement());
  control->AllocResources();
  TiXmlElement content("content");
  auto provider = std::make_unique<CDirectoryProvider>(&content, id);
  auto* directory = provider.get();
  CContainerUpdatingTestAccess::Install(*control, std::move(provider));
  auto original = std::make_shared<CGUIStaticItem>(CFileItem("album"));
  auto* sourceTag = original->GetMusicInfoTag();
  sourceTag->SetType("album");
  ASSERT_FALSE(original->HasPublishedDatabaseType());
  CContainerUpdatingTestAccess::StageResult(*directory, {original}, "", false);
  control->UpdateListProvider();
  auto row = std::dynamic_pointer_cast<CFileItem>(control->GetListItem(0));
  ASSERT_TRUE(row);
  ASSERT_NE(row.get(), original.get());
  ASSERT_TRUE(directory->OwnsPublishedRowMetadata(*row));
  ASSERT_TRUE(row->HasPublishedDatabaseType());
  const auto count = info.Register("Integer.IsGreater(Container(55).NumItems,0)", id);
  const auto selected = info.Register("String.IsEqual(Container(55).ListItem.DBType,album)", id);
  const auto direct = info.Register("String.IsEqual(ListItem.DBType,album)", id);
  ASSERT_TRUE(count && selected && direct);
  const auto check = [&](const INFO::InfoPtr& expression, const CFileItem* supplied,
                         bool expected, bool complete, bool scoped = false)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    GUIProcessingObservationScope::PublishedStaticRowScope witness(nullptr, scoped ? supplied : nullptr);
    EXPECT_EQ(expression->Get(id, supplied), expected);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto generation = [&]()
  { return port.current->WorkAvailable().ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation; };
  check(count, nullptr, true, true);
  check(selected, nullptr, true, true);
  check(direct, row.get(), true, true, true);
  check(direct, row.get(), true, false);
  sourceTag->SetType("song");
  check(selected, nullptr, true, true);

  auto before = generation();
  row->SetLabel("..");
  EXPECT_GT(generation(), before);
  check(count, nullptr, false, true);
  CFileItem replacement("replacement");
  replacement.GetMusicInfoTag()->SetType("song");
  before = generation();
  *row = replacement;
  EXPECT_GT(generation(), before);
  check(count, nullptr, true, true);
  check(selected, nullptr, false, true);
  check(direct, row.get(), false, true, true);
  before = generation();
  auto* escaped = row->GetMusicInfoTag();
  EXPECT_GT(generation(), before);
  ASSERT_FALSE(row->HasPublishedDatabaseType());
  escaped->SetType("album");
  check(selected, nullptr, true, false);
  check(direct, row.get(), true, false, true);
  *row = replacement;
  EXPECT_FALSE(row->HasPublishedDatabaseType());
  check(selected, nullptr, false, false);
  directory->Reset();
  EXPECT_FALSE(directory->OwnsPublishedRowMetadata(*row));
}

TEST_F(TestWindowGetControl, AdoptedDirectoryMetadataMapsPublishAndQualify)
{
  using KODI::GUILIB::GUIProcessingObservationScope;
  ScopedPropertyWakePort port;
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  constexpr int id = WINDOW_ID + 65;
  auto* window = new CGUIWindow(id, "");
  auto* control = new CGUIListContainer(id, 55, 0, 0, 100, 100, VERTICAL, CScroller{}, 0);
  window->AddControl(control);
  ASSERT_TRUE(manager.Add(window));
  struct Cleanup
  {
    CGUIWindowManager& manager;
    int id;
    ~Cleanup() { manager.Remove(id); }
  } cleanup{manager, id};
  CXBMCTinyXML layout;
  ASSERT_TRUE(layout.Parse(std::string{
      R"(<control><itemlayout width="100" height="20"/><focusedlayout width="100" height="20"/></control>)"}));
  control->LoadLayout(layout.RootElement());
  control->AllocResources();
  TiXmlElement content("content");
  auto provider = std::make_unique<CDirectoryProvider>(&content, id);
  auto* directory = provider.get();
  CContainerUpdatingTestAccess::Install(*control, std::move(provider));
  auto row = std::make_shared<CGUIStaticItem>(CFileItem("row"));
  auto second = std::make_shared<CGUIStaticItem>(CFileItem("replacement"));
  row->SetProperty("hdrtype.2", "dolbyvision");
  row->SetArt("fanart", "art.jpg");
  auto property = info.Register("String.IsEqual(Container(55).ListItem.Property(hdrtype.2),dolbyvision)", id);
  auto art = info.Register("String.IsEmpty(Container(55).ListItem.Art(fanart))", id);
  auto tag = info.Register("String.IsEmpty(Container(55).ListItem.Duration)", id);
  ASSERT_TRUE(property && art && tag);
  const auto check = [&](const INFO::InfoPtr& expression, bool value, bool complete)
  {
    info.ResetCache();
    GUIProcessingObservationScope scope(std::nullopt, true);
    EXPECT_EQ(expression->Get(id), value);
    EXPECT_EQ(scope.GetObservation().informationDependenciesComplete, complete);
  };
  const auto generation = [&]()
  { return port.current->WorkAvailable().ObserveExactReason(ApplicationWakeReason::GUI_STATE).generation; };
  CContainerUpdatingTestAccess::StageResult(*directory, {row}, "", false);
  EXPECT_FALSE(directory->OwnsPublishedRowMetadata(*row));
  control->UpdateListProvider();
  ASSERT_EQ(control->GetListItem(0).get(), row.get());
  ASSERT_TRUE(directory->OwnsPublishedRowMetadata(*row));
  check(property, true, true);
  check(art, false, true);
  check(tag, true, false);
  auto before = generation();
  row->SetProperty("hdrtype.2", "dolbyvision");
  EXPECT_EQ(generation(), before);
  row->ClearProperty("hdrtype.2");
  EXPECT_GT(generation(), before);
  check(property, false, true);
  before = generation();
  row->SetArt("fanart", "");
  EXPECT_GT(generation(), before);
  check(art, true, true);
  // Worker publication does not call into the container. No simultaneous
  // metadata access is attempted; this is a wake/lifetime test.
  before = generation();
  std::thread worker([&] { row->SetProperty("hdrtype.2", "dolbyvision"); });
  worker.join();
  EXPECT_GT(generation(), before);
  check(property, true, true);
  CContainerUpdatingTestAccess::StageResult(*directory, {second}, "", true);
  control->UpdateListProvider();
  ASSERT_NE(control->GetListItem(0).get(), second.get());
  EXPECT_FALSE(directory->OwnsPublishedRowMetadata(*row));
  EXPECT_FALSE(directory->OwnsPublishedRowMetadata(*second));
  auto adopted = control->GetListItem(0);
  ASSERT_TRUE(adopted);
  EXPECT_TRUE(directory->OwnsPublishedRowMetadata(*adopted));
  before = generation();
  row->SetProperty("hdrtype.2", "hdr10");
  second->SetProperty("hdrtype.2", "hdr10");
  EXPECT_EQ(generation(), before);
  check(property, false, true);
  before = generation();
  directory->Reset();
  EXPECT_GT(generation(), before);
  EXPECT_FALSE(directory->OwnsPublishedRowMetadata(*adopted));
  before = generation();
  adopted->SetProperty("hdrtype.2", "dolbyvision");
  EXPECT_EQ(generation(), before);
}

TEST_F(TestWindowGetControl, DirectoryMetadataObservationFollowsAdoptedRows)
{
  TiXmlElement content("content");
  CDirectoryProvider provider(&content, WINDOW_ID);
  CFileItem firstItem;
  firstItem.SetLabel("first");
  auto first = std::make_shared<CGUIStaticItem>(firstItem);
  CFileItem nextItem;
  nextItem.SetLabel("next");
  auto next = std::make_shared<CGUIStaticItem>(nextItem);
  std::vector<std::shared_ptr<CGUIListItem>> rows;

  CContainerUpdatingTestAccess::StageResult(provider, {first}, "first-target", false);
  ASSERT_TRUE(provider.Update(false));
  EXPECT_FALSE(provider.ItemPropertiesChanged());
  ASSERT_FALSE(provider.Update(false));
  EXPECT_FALSE(provider.ItemPropertiesChanged());

  first->SetProperty("test.metadata", "new-value");
  EXPECT_FALSE(provider.Update(false));
  EXPECT_TRUE(provider.ItemPropertiesChanged());
  provider.Fetch(rows);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows.front(), first);
  first->SetProperty("test.metadata", "new-value");
  EXPECT_FALSE(provider.Update(false));
  EXPECT_FALSE(provider.ItemPropertiesChanged());
  first->SetArt("thumb", "new-thumb");
  EXPECT_FALSE(provider.Update(false));
  EXPECT_TRUE(provider.ItemPropertiesChanged());

  // A shared result is copied. Its original rows and the previous adopted
  // rows cannot contribute revisions to the newly adopted collection.
  CContainerUpdatingTestAccess::StageResult(provider, {next}, "next-target", true);
  ASSERT_TRUE(provider.Update(false));
  EXPECT_FALSE(provider.ItemPropertiesChanged());
  provider.Fetch(rows);
  ASSERT_EQ(rows.size(), 1u);
  ASSERT_NE(rows.front().get(), next.get());
  first->SetLabel("retired");
  next->SetLabel("not adopted");
  EXPECT_FALSE(provider.Update(false));
  EXPECT_FALSE(provider.ItemPropertiesChanged());
  rows.front()->SetLabel("adopted change");
  EXPECT_FALSE(provider.Update(false));
  EXPECT_TRUE(provider.ItemPropertiesChanged());

  provider.Reset();
  EXPECT_FALSE(provider.ItemPropertiesChanged());
  rows.front()->SetLabel("after reset");
  EXPECT_FALSE(provider.Update(false));
  EXPECT_FALSE(provider.ItemPropertiesChanged());
}

TEST_F(TestWindowGetControl, DirectoryResultRequiresCurrentRequestConfiguration)
{
  TiXmlElement content("content");
  CDirectoryProvider provider(&content, WINDOW_ID);
  CFileItem firstItem;
  firstItem.SetLabel("adopted");
  auto first = std::make_shared<CGUIStaticItem>(firstItem);
  CFileItem secondItem;
  secondItem.SetLabel("replacement");
  auto second = std::make_shared<CGUIStaticItem>(secondItem);
  std::vector<std::shared_ptr<CGUIListItem>> rows;

  CContainerUpdatingTestAccess::StageResult(provider, {first}, "old-target", false);
  ASSERT_TRUE(provider.Update(false));
  const auto original = CContainerUpdatingTestAccess::ConfigurationGeneration(provider);
  ASSERT_TRUE(CContainerUpdatingTestAccess::StageForConfiguration(provider, original, {second}));

  // Changing multiple inputs is one owner transaction. Empty URL avoids
  // launching a real directory job in this fixture.
  CContainerUpdatingTestAccess::SetRequestLabels(provider);
  EXPECT_FALSE(provider.Update(false));
  const auto current = CContainerUpdatingTestAccess::ConfigurationGeneration(provider);
  EXPECT_EQ(current, original + 1);
  EXPECT_FALSE(provider.IsUpdating());
  provider.Fetch(rows);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows.front(), first);

  // A later completion from the old configuration cannot replace the rows.
  bool accepted = true;
  std::thread worker([&]()
  {
    accepted = CContainerUpdatingTestAccess::StageForConfiguration(provider, original, {second});
  });
  worker.join();
  EXPECT_FALSE(accepted);
  EXPECT_FALSE(provider.IsUpdating());
  EXPECT_FALSE(provider.Update(false));
  EXPECT_EQ(CContainerUpdatingTestAccess::ConfigurationGeneration(provider), current);

  ASSERT_TRUE(CContainerUpdatingTestAccess::StageForConfiguration(provider, current, {second}));
  ASSERT_TRUE(provider.Update(false));
  provider.Fetch(rows);
  ASSERT_EQ(rows.size(), 1u);
  EXPECT_EQ(rows.front(), second);
  EXPECT_EQ(CContainerUpdatingTestAccess::Target(provider, *second), "result-target");
}

TEST_F(TestWindowGetControl, DirectoryExtractedCallbackCannotAccessDestroyedProvider)
{
  TiXmlElement content("content");
  auto provider = std::make_unique<CDirectoryProvider>(&content, WINDOW_ID);
  constexpr unsigned int id = 0xfffffff1u;
  auto extracted = CContainerUpdatingTestAccess::AdmitRequest(*provider, id);
  std::promise<void> dispatch;
  auto ready = dispatch.get_future();
  std::thread worker([callback = extracted, ready = std::move(ready)]() mutable
  {
    ready.wait();
    callback->OnJobComplete(id, false, nullptr);
  });
  provider.reset();
  dispatch.set_value();
  worker.join();
  // The registration and its section survive independently of the provider.
  EXPECT_EQ(extracted.use_count(), 1);
}

TEST_F(TestWindowGetControl, ContainerConditionPreservesProviderStateAndRefresh)
{
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  constexpr int id = WINDOW_ID + 61;
  auto* dialog = new CGUIDialog(id, "");
  auto* control = new CGUIListContainer(id, 55, 0, 0, 100, 100, VERTICAL, CScroller{}, 0);
  TiXmlElement content("content");
  auto provider = std::make_unique<CDirectoryProvider>(&content, id);
  auto* directory = provider.get();
  CContainerUpdatingTestAccess::Install(*control, std::move(provider));
  dialog->AddControl(control);
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  info.ResetCache();
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
  EXPECT_TRUE(directory->OnEventPublished());
  // A newly invalidated provider must not bypass the existing expression epoch.
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
  info.ResetCache();
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
  EXPECT_EQ(hook->opens, 0u);
  EXPECT_EQ(hook->closes, 0u);
  EXPECT_TRUE(info.EvaluateBool("Container(55).IsUpdating", id));
  manager.RemoveDialog(id);
  manager.Remove(id);
}

TEST_F(TestWindowGetControl, ContendedContainerProviderDoesNotPublishFailedObservation)
{
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  auto& info = gui.GetInfoManager();
  constexpr int id = WINDOW_ID + 62;
  auto* dialog = new CGUIDialog(id, "");
  auto* control = new CGUIListContainer(id, 55, 0, 0, 100, 100, VERTICAL, CScroller{}, 0);
  TiXmlElement content("content");
  auto provider = std::make_unique<CDirectoryProvider>(&content, id);
  auto* directory = provider.get();
  CContainerUpdatingTestAccess::Install(*control, std::move(provider));
  dialog->AddControl(control);
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  for (bool subscription : {false, true})
  {
    directory->Reset();
    info.ResetCache();
    EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
    info.ResetCache();
    std::promise<void> ready, release;
    auto released = release.get_future();
    std::thread holder([&]
    {
      std::unique_lock lock(CContainerUpdatingTestAccess::Section(*directory, subscription));
      ready.set_value();
      released.wait_for(std::chrono::seconds(3));
    });
    ready.get_future().wait();
    hook->opens = hook->closes = 0;
    bool signalled = false;
    hook->onOpen = [&]
    {
      release.set_value();
      signalled = true;
      directory->OnEventPublished();
    };
    EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
    hook->onOpen = {};
    if (!signalled)
      release.set_value();
    holder.join();
    EXPECT_EQ(hook->opens, 1u);
    EXPECT_EQ(hook->closes, 1u);
    EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
    EXPECT_EQ(hook->opens, 1u);
    EXPECT_EQ(hook->closes, 1u);
  }
  manager.RemoveDialog(id);
  manager.Remove(id);
}

TEST_F(TestWindowGetControl, UnknownContainerProviderRetainsLanguageBoundary)
{
  class UnknownProvider final : public IListProvider
  {
  public:
    UnknownProvider() : IListProvider(0) {}
    std::unique_ptr<IListProvider> Clone() override { return std::make_unique<UnknownProvider>(); }
    bool Update(bool) override { return false; }
    void Fetch(std::vector<std::shared_ptr<CGUIListItem>>&) override {}
    bool IsUpdating() const override { return true; }
    bool OnClick(const std::shared_ptr<CGUIListItem>&) override { return false; }
  };
  auto& gui = *CServiceBroker::GetGUI();
  auto& manager = gui.GetWindowManager();
  constexpr int id = WINDOW_ID + 63;
  auto* dialog = new CGUIDialog(id, "");
  auto* control = new CGUIListContainer(id, 55, 0, 0, 100, 100, VERTICAL, CScroller{}, 0);
  CContainerUpdatingTestAccess::Install(*control, std::make_unique<UnknownProvider>());
  dialog->AddControl(control);
  ASSERT_TRUE(manager.Add(dialog));
  manager.RegisterDialog(dialog);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  gui.GetInfoManager().ResetCache();
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
  EXPECT_EQ(hook->opens, 1u);
  EXPECT_EQ(hook->closes, 1u);
  manager.RemoveDialog(id);
  manager.Remove(id);
}

TEST_F(TestWindowGetControl, ContainerConditionPreservesExternalProviderPrecedence)
{
  using namespace KODI::GUILIB::GUIINFO;
  class ExternalProvider : public CGUIControlsGUIInfo
  {
  public:
    bool GetBool(bool& value, const CGUIListItem*, int, const CGUIInfo& info) const override
    {
      if (info.GetInfo() != CONTAINER_ISUPDATING)
        return false;
      value = true;
      return true;
    }
  } provider;
  auto& info = CServiceBroker::GetGUI()->GetInfoManager();
  info.RegisterInfoProvider(&provider);
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  EXPECT_TRUE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
  EXPECT_EQ(hook->opens, 1u);
  EXPECT_EQ(hook->closes, 1u);
  info.UnregisterInfoProvider(&provider);
  // No control is present; even a negative answer needs the regular chain.
  EXPECT_FALSE(XBMCAddon::xbmc::getCondVisibility("Container(55).IsUpdating"));
  EXPECT_EQ(hook->opens, 2u);
  EXPECT_EQ(hook->closes, 2u);
}

TEST_F(TestWindowGetControl, ContainerProviderObservationPreservesStaticAndCompositeSemantics)
{
  TiXmlElement content("content");
  CDirectoryProvider directory(&content, WINDOW_ID);
  EXPECT_EQ(directory.TryIsUpdating(), std::optional<bool>{false});
  EXPECT_TRUE(directory.OnEventPublished());
  EXPECT_EQ(directory.TryIsUpdating(), std::optional<bool>{true});
  CStaticListProvider staticProvider(std::vector<CGUIStaticItemPtr>{});
  EXPECT_EQ(staticProvider.TryIsUpdating(), std::optional<bool>{false});
  class Composite final : public CMultiProvider
  {
  public:
    Composite() : CMultiProvider(nullptr, WINDOW_ID) {}
    bool IsUpdating() const override { return true; }
  } custom;
  EXPECT_FALSE(custom.TryIsUpdating().has_value());
  CMultiProvider empty(nullptr, WINDOW_ID);
  EXPECT_EQ(empty.TryIsUpdating(), std::optional<bool>{false});

  TiXmlElement parent("root");
  auto* dynamic = new TiXmlElement("content");
  dynamic->LinkEndChild(new TiXmlText("plugin://test/"));
  parent.LinkEndChild(dynamic);
  auto* fixed = new TiXmlElement("content");
  fixed->LinkEndChild(new TiXmlElement("item"));
  parent.LinkEndChild(fixed);
  CMultiProvider mixed(dynamic, WINDOW_ID);
  EXPECT_EQ(mixed.TryIsUpdating(), std::optional<bool>{false});
  // A cloned directory provider has INVALIDATED state. Its static sibling
  // remains idle; the composite must report the pending directory update.
  auto cloned = mixed.Clone();
  EXPECT_EQ(cloned->TryIsUpdating(), std::optional<bool>{true});
}

namespace
{
using XBMCAddon::xbmcgui::ModalWindowLifetime;

// Exercise the production modal loop without opening a native window or
// sending synchronous GUI messages from the headless fixture.
class ModalLoopProbe : public XBMCAddon::xbmcgui::Window
{
public:
  ModalLoopProbe() : Window(WINDOW_ID) { existingWindow = false; }
  ~ModalLoopProbe() override { existingWindow = true; }
  void show() override { ++shows; }
  void close() override
  {
    ++closes;
    m_modalLifetime.Close();
  }
  unsigned int shows{0};
  unsigned int closes{0};
};
} // namespace

TEST_F(TestWindowGetControl, ModalLifetimeCloseBeforeWaitIsLatched)
{
  ModalWindowLifetime lifetime;
  ModalWindowLifetime::Session session(lifetime);
  ASSERT_TRUE(static_cast<bool>(session));
  ASSERT_TRUE(lifetime.IsActive());
  lifetime.Close();
  EXPECT_FALSE(lifetime.IsActive());
  EXPECT_TRUE(lifetime.GetEvent().Wait(std::chrono::milliseconds(0)));
  EXPECT_FALSE(lifetime.GetEvent().Wait(std::chrono::milliseconds(0)));
}

TEST_F(TestWindowGetControl, ModalLifetimeActionNotificationRearmsWithoutManualReset)
{
  ModalWindowLifetime lifetime;
  ModalWindowLifetime::Session session(lifetime);
  ASSERT_TRUE(static_cast<bool>(session));
  lifetime.Notify();
  EXPECT_TRUE(lifetime.GetEvent().Wait(std::chrono::milliseconds(0)));
  // A second publication after consuming the first notification must survive.
  lifetime.Notify();
  EXPECT_TRUE(lifetime.GetEvent().Wait(std::chrono::milliseconds(0)));
  EXPECT_FALSE(lifetime.GetEvent().Wait(std::chrono::milliseconds(0)));
  EXPECT_TRUE(lifetime.IsActive());
}

TEST_F(TestWindowGetControl, ModalLifetimeExternalCloseWakesBlockedWait)
{
  ModalWindowLifetime lifetime;
  ModalWindowLifetime::Session session(lifetime);
  ASSERT_TRUE(static_cast<bool>(session));
  auto result = std::async(std::launch::async, [&]
  {
    return lifetime.GetEvent().Wait(std::chrono::seconds(2));
  });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (lifetime.GetEvent().getNumWaits() == 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  EXPECT_GT(lifetime.GetEvent().getNumWaits(), 0);
  lifetime.Close();
  EXPECT_TRUE(result.get());
  EXPECT_FALSE(lifetime.IsActive());
}

TEST_F(TestWindowGetControl, ModalLifetimeCannotReopenUntilPriorSessionUnwinds)
{
  ModalWindowLifetime lifetime;
  {
    ModalWindowLifetime::Session session(lifetime);
    ASSERT_TRUE(static_cast<bool>(session));
    ModalWindowLifetime::Session nested(lifetime);
    EXPECT_FALSE(static_cast<bool>(nested));
    lifetime.Close();
    ModalWindowLifetime::Session closing(lifetime);
    EXPECT_FALSE(static_cast<bool>(closing));
    EXPECT_FALSE(lifetime.IsActive());
  }
  lifetime.Notify();
  ModalWindowLifetime::Session next(lifetime);
  EXPECT_TRUE(static_cast<bool>(next));
  EXPECT_TRUE(lifetime.IsActive());
  EXPECT_FALSE(lifetime.GetEvent().Wait(std::chrono::milliseconds(0)));
}

TEST_F(TestWindowGetControl, ModalLifetimeRetirementRevokesAndPreventsReadmission)
{
  ModalWindowLifetime lifetime;
  {
    ModalWindowLifetime::Session session(lifetime);
    ASSERT_TRUE(static_cast<bool>(session));
    lifetime.Retire();
    EXPECT_FALSE(lifetime.IsActive());
    EXPECT_TRUE(lifetime.GetEvent().Wait(std::chrono::milliseconds(0)));
  }
  ModalWindowLifetime::Session rejected(lifetime);
  EXPECT_FALSE(static_cast<bool>(rejected));
  EXPECT_FALSE(lifetime.IsActive());
}

TEST_F(TestWindowGetControl, ModalLifetimeCallbackCloseSkipsAnotherLanguageWait)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  ModalLoopProbe window;
  hook->waitResult = true;
  unsigned int callbacks = 0;
  hook->onPending = [&]
  {
    ++callbacks;
    window.close();
  };
  window.doModal();
  EXPECT_EQ(callbacks, 1u);
  EXPECT_EQ(hook->waits, 0u);
  hook->onPending = {};
}

TEST_F(TestWindowGetControl, ModalLifetimeNestedModalCallCannotStealOwner)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  ModalLoopProbe window;
  hook->waitResult = true;
  unsigned int callbacks = 0;
  hook->onPending = [&]
  {
    if (++callbacks == 1)
      window.doModal();
    window.close();
  };
  window.doModal();
  EXPECT_EQ(callbacks, 1u);
  EXPECT_EQ(hook->waits, 0u);
  hook->onPending = {};
}

TEST_F(TestWindowGetControl, ModalEventWindowUsesSupportedHookWithoutPolling)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  ModalLoopProbe window;
  unsigned int handled = 0;
  hook->onModal = [&](CEvent&, CEvent&, const std::function<bool()>& active) {
    ++handled;
    EXPECT_TRUE(active());
    window.close();
    EXPECT_FALSE(active());
    return true;
  };
  window.doModal();
  EXPECT_EQ(handled, 1u);
  EXPECT_EQ(window.closes, 1u);
  EXPECT_EQ(hook->waits, 0u);
  hook->onModal = {};
}

TEST_F(TestWindowGetControl, ModalEventWindowClosesOnTerminalNotification)
{
  XBMCAddon::AddonClass::Ref<DisposalProbeHook> hook(new DisposalProbeHook);
  XBMCAddon::SetLanguageHookGuard language(hook.get());
  ModalLoopProbe window;
  hook->onModal = [](CEvent&, CEvent&, const std::function<bool()>& active) {
    EXPECT_TRUE(active());
    return true;
  };
  window.doModal();
  EXPECT_EQ(window.closes, 1u);
  EXPECT_EQ(hook->waits, 0u);
  hook->onModal = {};
}
