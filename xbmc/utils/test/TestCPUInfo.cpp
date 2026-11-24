/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#if defined(TARGET_WINDOWS)
#  include <windows.h>
#endif

#include "ServiceBroker.h"
#include "settings/AdvancedSettings.h"
#include "settings/SettingsComponent.h"
#include "utils/CPUInfo.h"
#include "utils/Temperature.h"
#include "utils/XTimeUtils.h"

#include <gtest/gtest.h>

struct TestCPUInfo : public ::testing::Test
{
  TestCPUInfo() { CServiceBroker::RegisterCPUInfo(CCPUInfo::GetCPUInfo()); }

  ~TestCPUInfo() { CServiceBroker::UnregisterCPUInfo(); }
};

namespace
{
class CCPUInfoObservationHarness final : public CCPUInfo
{
public:
  int CalculateUsedPercentage() override
  {
    if (m_publishSample)
    {
      MarkUsageSampled();
      m_publishSample = false;
    }
    return m_value;
  }
  float GetCPUFrequency() override { return 0.0f; }
  bool GetTemperature(CTemperature& temperature) override
  {
    temperature.SetValid(false);
    return false;
  }
  void PublishSample(int value)
  {
    m_value = value;
    m_publishSample = true;
  }

private:
  int m_value{};
  bool m_publishSample{};
};
} // namespace

TEST_F(TestCPUInfo, GetUsedPercentage)
{
  EXPECT_GE(CServiceBroker::GetCPUInfo()->GetUsedPercentage(), 0);
}

TEST(TestCPUInfoObservation, ReusesExistingCounterRefreshWithoutCreatingDuplicateSamples)
{
  CCPUInfoObservationHarness cpu;
  cpu.PublishSample(0);
  const auto first = cpu.GetUsedPercentageObservation();
  EXPECT_EQ(first.percentage, 0);
  EXPECT_EQ(first.generation, 1U);
  ASSERT_NE(first.sampledAt, CCPUInfo::UsageObservation::Clock::time_point{});

  const auto repeated = cpu.GetUsedPercentageObservation();
  EXPECT_EQ(repeated.generation, first.generation);
  EXPECT_EQ(repeated.sampledAt, first.sampledAt);

  cpu.PublishSample(73);
  const auto second = cpu.GetUsedPercentageObservation();
  EXPECT_EQ(second.percentage, 73);
  EXPECT_EQ(second.generation, first.generation + 1);
  EXPECT_GE(second.sampledAt, first.sampledAt);
  EXPECT_GE(second.representedDuration, CCPUInfo::UsageObservation::Clock::duration::zero());
}

TEST_F(TestCPUInfo, GetCPUCount)
{
  EXPECT_GT(CServiceBroker::GetCPUInfo()->GetCPUCount(), 0);
}

TEST_F(TestCPUInfo, GetCPUFrequency)
{
  EXPECT_GE(CServiceBroker::GetCPUInfo()->GetCPUFrequency(), 0.f);
}

#if defined(TARGET_WINDOWS) or defined(TARGET_DARWIN_OSX)
TEST_F(TestCPUInfo, DISABLED_GetTemperature)
#else
TEST_F(TestCPUInfo, GetTemperature)
#endif
{
  CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_cpuTempCmd = "echo '50 c'";
  CTemperature t;
  EXPECT_TRUE(CServiceBroker::GetCPUInfo()->GetTemperature(t));
  EXPECT_TRUE(t.IsValid());
  EXPECT_EQ(t.ToCelsius(), 50);
}

TEST_F(TestCPUInfo, CoreInfo)
{
  ASSERT_TRUE(CServiceBroker::GetCPUInfo()->HasCoreId(0));
  const CoreInfo c = CServiceBroker::GetCPUInfo()->GetCoreInfo(0);
  EXPECT_TRUE(c.m_id == 0);
}

TEST_F(TestCPUInfo, GetCoresUsageString)
{
  EXPECT_STRNE("", CServiceBroker::GetCPUInfo()->GetCoresUsageString().c_str());
}

TEST_F(TestCPUInfo, GetCPUFeatures)
{
  unsigned int a = CServiceBroker::GetCPUInfo()->GetCPUFeatures();
  (void)a;
}
