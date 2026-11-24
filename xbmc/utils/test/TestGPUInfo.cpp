/*
 *  Copyright (C) 2023 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ServiceBroker.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/GpuInfo.h"

#include <memory>

#include <gtest/gtest.h>

namespace
{
class TestableGPUInfo : public CGPUInfo
{
public:
  bool commandSucceeds{true};
  bool platformSucceeds{};
  int commandCalls{};
  int platformCalls{};

protected:
  bool SupportsCustomTemperatureCommand() const override { return true; }
  bool SupportsPlatformTemperature() const override { return true; }
  bool GetGPUPlatformTemperature(CTemperature& temperature) const override
  {
    auto* self = const_cast<TestableGPUInfo*>(this);
    ++self->platformCalls;
    if (!platformSucceeds)
      return false;
    temperature = CTemperature::CreateFromCelsius(42.0);
    return true;
  }
  bool GetGPUTemperatureFromCommand(CTemperature& temperature,
                                    const std::string& cmd) const override
  {
    auto* self = const_cast<TestableGPUInfo*>(this);
    ++self->commandCalls;
    EXPECT_EQ(cmd, "configured command");
    if (!commandSucceeds)
      return false;
    temperature = CTemperature::CreateFromCelsius(51.0);
    return true;
  }
};
} // namespace

class TestGPUInfo : public ::testing::Test
{
protected:
  TestGPUInfo()
    : m_originalCommand(CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_gpuTempCmd)
  {
  }

  ~TestGPUInfo() override
  {
    CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_gpuTempCmd = m_originalCommand;
  }

  std::string m_originalCommand;
};

#if defined(TARGET_WINDOWS)
TEST_F(TestGPUInfo, DISABLED_GetTemperatureFromCmd)
#else
TEST_F(TestGPUInfo, GetTemperatureFromCmd)
#endif
{
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_gpuTempCmd = "echo '50 c'";
  std::unique_ptr<CGPUInfo> gpuInfo = CGPUInfo::GetGPUInfo();
  EXPECT_NE(gpuInfo, nullptr);
  CTemperature t;
  bool success = gpuInfo->GetTemperature(t);
  EXPECT_TRUE(success);
  EXPECT_TRUE(t.IsValid());
  EXPECT_EQ(t.ToCelsius(), 50);
}

TEST_F(TestGPUInfo, CustomCommandHasPrecedenceOverPlatformTemperature)
{
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_gpuTempCmd =
      "configured command";
  TestableGPUInfo gpuInfo;
  CTemperature temperature;

  ASSERT_TRUE(gpuInfo.HasCustomTemperatureCommandConfigured());
  EXPECT_EQ(gpuInfo.commandCalls, 0);
  ASSERT_TRUE(gpuInfo.GetTemperature(temperature));
  EXPECT_DOUBLE_EQ(temperature.ToCelsius(), 51.0);
  EXPECT_EQ(gpuInfo.commandCalls, 1);
  EXPECT_EQ(gpuInfo.platformCalls, 0);
}

TEST_F(TestGPUInfo, FailedCustomCommandFallsBackToPlatformTemperature)
{
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_gpuTempCmd =
      "configured command";
  TestableGPUInfo gpuInfo;
  gpuInfo.commandSucceeds = false;
  gpuInfo.platformSucceeds = true;
  CTemperature temperature;

  ASSERT_TRUE(gpuInfo.GetTemperature(temperature));
  EXPECT_DOUBLE_EQ(temperature.ToCelsius(), 42.0);
  EXPECT_EQ(gpuInfo.commandCalls, 1);
  EXPECT_EQ(gpuInfo.platformCalls, 1);
}

TEST_F(TestGPUInfo, FailedCustomCommandWithoutPlatformTemperatureRemainsUnavailable)
{
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_gpuTempCmd =
      "configured command";
  TestableGPUInfo gpuInfo;
  gpuInfo.commandSucceeds = false;
  CTemperature temperature = CTemperature::CreateFromCelsius(12.0);

  EXPECT_FALSE(gpuInfo.GetTemperature(temperature));
  EXPECT_FALSE(temperature.IsValid());
  EXPECT_EQ(gpuInfo.commandCalls, 1);
  EXPECT_EQ(gpuInfo.platformCalls, 1);
}
