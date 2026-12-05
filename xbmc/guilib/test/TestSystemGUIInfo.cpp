/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIInfoManager.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "guilib/guiinfo/SystemGUIInfo.h"

#include <gtest/gtest.h>

#include <cctype>
#include <string>
#include <utility>

using namespace KODI::GUILIB::GUIINFO;

TEST(TestSystemGUIInfo, TranslatesHDRGUICompositeCondition)
{
  CGUIInfoManager infoManager;

  EXPECT_EQ(infoManager.TranslateString("System.IsHDRGUIComposite"),
            SYSTEM_IS_HDR_GUI_COMPOSITE);
}

TEST(TestSystemGUIInfo, InvariantPlatformLiteralsMatchProviderWithoutGuiOwnership)
{
  const std::pair<const char*, int> conditions[] = {
      {"System.Platform.Linux", SYSTEM_PLATFORM_LINUX},
      {"System.Platform.Windows", SYSTEM_PLATFORM_WINDOWS},
      {"System.Platform.UWP", SYSTEM_PLATFORM_UWP},
      {"System.Platform.Darwin", SYSTEM_PLATFORM_DARWIN},
      {"System.Platform.OSX", SYSTEM_PLATFORM_DARWIN_OSX},
      {"System.Platform.IOS", SYSTEM_PLATFORM_DARWIN_IOS},
      {"System.Platform.TVOS", SYSTEM_PLATFORM_DARWIN_TVOS},
      {"System.Platform.Android", SYSTEM_PLATFORM_ANDROID},
      {"System.Platform.WebOS", SYSTEM_PLATFORM_WEBOS},
  };

  CSystemGUIInfo provider;
  for (const auto& [literal, infoId] : conditions)
  {
    const auto observed = CSystemGUIInfo::EvaluateInvariantPlatformCondition(literal);
    ASSERT_TRUE(observed.has_value()) << literal;
    std::string lowerCaseLiteral{literal};
    for (char& character : lowerCaseLiteral)
      character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
    EXPECT_EQ(observed,
              CSystemGUIInfo::EvaluateInvariantPlatformCondition(lowerCaseLiteral));

    bool providerValue{};
    const CGUIInfo info{infoId};
    ASSERT_TRUE(provider.GetBool(providerValue, nullptr, 0, info)) << literal;
    EXPECT_EQ(*observed, providerValue) << literal;
  }
  EXPECT_FALSE(CSystemGUIInfo::EvaluateInvariantPlatformCondition(
                   "System.Platform.Linux | System.Platform.Windows")
                   .has_value());
  EXPECT_FALSE(CSystemGUIInfo::EvaluateInvariantPlatformCondition("System.Platform.Unknown")
                   .has_value());
}

TEST(TestSystemGUIInfo, RegistersGpuTelemetryLabelsAndAvailability)
{
  CGUIInfoManager infoManager;
  const std::pair<const char*, uint32_t> labels[] = {
      {"System.GpuDeviceName", SYSTEM_GPU_DEVICE_NAME},
      {"System.GpuUsage", SYSTEM_GPU_USAGE},
      {"System.GpuUsageLabel", SYSTEM_GPU_USAGE_LABEL},
      {"System.GpuMemoryUsage", SYSTEM_GPU_MEMORY_USAGE},
      {"System.GpuMemoryUsed", SYSTEM_GPU_MEMORY_USED},
      {"System.GpuMemoryTotal", SYSTEM_GPU_MEMORY_TOTAL},
      {"System.GpuPower", SYSTEM_GPU_POWER},
      {"System.GpuClock", SYSTEM_GPU_CLOCK},
      {"System.GpuMemoryClock", SYSTEM_GPU_MEMORY_CLOCK},
      {"System.KodiGpuGraphicsUsage", SYSTEM_KODI_GPU_GRAPHICS_USAGE},
      {"System.KodiGpuVideoEngineUsage", SYSTEM_KODI_GPU_VIDEO_ENGINE_USAGE},
      {"System.HasGpuUsage", SYSTEM_HAS_GPU_USAGE},
      {"System.HasGpuTemperature", SYSTEM_HAS_GPU_TEMPERATURE},
      {"System.HasGpuMemoryUsage", SYSTEM_HAS_GPU_MEMORY_USAGE},
      {"System.HasKodiGpuGraphicsUsage", SYSTEM_HAS_KODI_GPU_GRAPHICS_USAGE},
      {"System.HasKodiGpuVideoEngineUsage", SYSTEM_HAS_KODI_GPU_VIDEO_USAGE},
  };
  for (const auto& [name, id] : labels)
    EXPECT_EQ(infoManager.TranslateString(name), id) << name;
  EXPECT_EQ(infoManager.TranslateString("System.GpuTemperature"), SYSTEM_GPU_TEMPERATURE);
  EXPECT_EQ(infoManager.TranslateString("System.CpuUsage"), SYSTEM_CPU_USAGE);
  EXPECT_EQ(infoManager.TranslateString("System.CpuUsageTotal"), SYSTEM_CPU_USAGE_TOTAL);
}

TEST(TestSystemGUIInfo, RegistersParameterizedResourceStatisticsAndPreservesCpuLabels)
{
  CGUIInfoManager infoManager;
  EXPECT_GT(infoManager.TranslateString("System.ResourceCurrent(cpu)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceMinimum(ram)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceAverage(gputemperature)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceMaximum(gpupower)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridCurrent(fps)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridMinimum(ram)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridAverage(gputemperature)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridMaximum(gpupower)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.HasResourceStatistic(cpu)"), 0);
  EXPECT_EQ(infoManager.TranslateString("System.ResourceMonitoringDuration"),
            SYSTEM_RESOURCE_MONITORING_DURATION);
  EXPECT_EQ(infoManager.TranslateString("System.ResourceSamplingDuration"),
            SYSTEM_RESOURCE_SAMPLING_DURATION);
  EXPECT_EQ(infoManager.TranslateString("System.CpuUsage"), SYSTEM_CPU_USAGE);
  EXPECT_EQ(infoManager.TranslateString("System.CpuUsageTotal"), SYSTEM_CPU_USAGE_TOTAL);
}
