/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "settings/lib/ISettingCallback.h"
#include "settings/lib/ISettingsHandler.h"
#include "settings/lib/SettingsManager.h"
#include "utils/XBMCTinyXML.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <thread>
#include <vector>

class CSettingsManagerTestAccess
{
public:
  static bool CanEnterLifecycleFromAnotherThread(CSettingsManager& manager)
  {
    bool acquired{false};
    std::thread contender([&]() {
      acquired = manager.m_lifecycleCritical.try_lock();
      if (acquired)
        manager.m_lifecycleCritical.unlock();
    });
    contender.join();
    return acquired;
  }
};

namespace
{
constexpr const char* SETTING_ID = "test.value";

class CTestSettingCallback : public ISettingCallback
{
public:
  CTestSettingCallback(CSettingsManager& manager, std::shared_ptr<unsigned int> callCount)
    : m_manager(manager), m_callCount(std::move(callCount))
  {
  }

  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override
  {
    ++*m_callCount;
    m_values.emplace_back(m_manager.GetString(SETTING_ID));
    return m_values.back() != "rejected";
  }

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override
  {
    m_changedValues.emplace_back(m_manager.GetString(SETTING_ID));
  }

  const std::vector<std::string>& Values() const { return m_values; }
  const std::vector<std::string>& ChangedValues() const { return m_changedValues; }

private:
  CSettingsManager& m_manager;
  std::shared_ptr<unsigned int> m_callCount;
  std::vector<std::string> m_values;
  std::vector<std::string> m_changedValues;
};

class CTestSettingsHandler : public ISettingsHandler
{
public:
  explicit CTestSettingsHandler(CSettingsManager& manager) : m_manager(manager) {}

  void OnSettingsUnloaded() override
  {
    m_unloaded = true;
    m_concurrentLifecycleEntry =
        CSettingsManagerTestAccess::CanEnterLifecycleFromAnotherThread(m_manager);
  }

  bool WasUnloaded() const { return m_unloaded; }
  bool ConcurrentLifecycleEntryWasPossible() const { return m_concurrentLifecycleEntry; }

private:
  CSettingsManager& m_manager;
  bool m_unloaded{false};
  bool m_concurrentLifecycleEntry{false};
};
} // namespace

TEST(TestSettingsManagerLocking, InitializeAndRuntimeCallbacksPreserveSemantics)
{
  CXBMCTinyXML definitions;
  ASSERT_TRUE(definitions.Parse(std::string{R"xml(
    <settings version="2">
      <section id="test">
        <category id="test">
          <group id="1">
            <setting id="test.value" type="string">
              <level>4</level>
              <default>initial</default>
            </setting>
          </group>
        </category>
      </section>
    </settings>)xml"}));

  CSettingsManager manager;
  ASSERT_TRUE(manager.Initialize(definitions.RootElement()));
  manager.SetInitialized();
  manager.SetLoaded();
  ASSERT_EQ("initial", manager.GetString(SETTING_ID));

  auto callCount = std::make_shared<unsigned int>(0);
  {
    CTestSettingCallback callback(manager, callCount);
    manager.RegisterCallback(&callback, {SETTING_ID});

    EXPECT_TRUE(manager.SetString(SETTING_ID, "accepted"));
    EXPECT_EQ("accepted", manager.GetString(SETTING_ID));
    EXPECT_EQ((std::vector<std::string>{"accepted"}), callback.Values());
    EXPECT_EQ((std::vector<std::string>{"accepted"}), callback.ChangedValues());

    EXPECT_FALSE(manager.SetString(SETTING_ID, "rejected"));
    EXPECT_EQ("accepted", manager.GetString(SETTING_ID));
    EXPECT_EQ((std::vector<std::string>{"accepted", "rejected", "accepted"}),
              callback.Values());
    EXPECT_EQ((std::vector<std::string>{"accepted"}), callback.ChangedValues());

    manager.UnregisterCallback(&callback);
  }

  const unsigned int callsBeforeCallbackDestruction = *callCount;
  EXPECT_TRUE(manager.SetString(SETTING_ID, "after-callback"));
  EXPECT_EQ(callsBeforeCallbackDestruction, *callCount);
}

TEST(TestSettingsManagerLocking, UnloadExcludesConcurrentLifecycleTransactionsThroughNotification)
{
  CXBMCTinyXML definitions;
  ASSERT_TRUE(definitions.Parse(std::string{R"xml(
    <settings version="2">
      <section id="test">
        <category id="test">
          <group id="1">
            <setting id="test.value" type="string">
              <level>4</level>
              <default>initial</default>
            </setting>
          </group>
        </category>
      </section>
    </settings>)xml"}));

  CSettingsManager manager;
  ASSERT_TRUE(manager.Initialize(definitions.RootElement()));
  manager.SetInitialized();
  manager.SetLoaded();
  ASSERT_TRUE(manager.SetString(SETTING_ID, "runtime"));

  CTestSettingsHandler handler(manager);
  manager.RegisterSettingsHandler(&handler);
  manager.Unload();

  EXPECT_TRUE(handler.WasUnloaded());
  EXPECT_FALSE(handler.ConcurrentLifecycleEntryWasPossible());
  EXPECT_EQ("initial", manager.GetString(SETTING_ID));

  manager.UnregisterSettingsHandler(&handler);
}
