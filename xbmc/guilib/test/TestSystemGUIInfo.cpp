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
#include "guilib/guiinfo/GUIInfoProvider.h"
#include "guilib/guiinfo/SystemGUIInfo.h"
#include "settings/DisplaySettings.h"
#include "windowing/GraphicContext.h"

#include <gtest/gtest.h>

#include <cctype>
#include <limits>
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
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridCurrent(videofps)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.HasResourceStatistic(videofps)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridMinimum(ram)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridAverage(gputemperature)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridMaximum(gpupower)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.HasResourceStatistic(cpu)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.HasResourceStatistic(kodigraphics)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridCurrent(kodigraphics)"), 0);
  EXPECT_GT(infoManager.TranslateString("System.ResourceGridAverage(kodivideo)"), 0);
  EXPECT_EQ(infoManager.TranslateString("System.ResourceMonitoringDuration"),
            SYSTEM_RESOURCE_MONITORING_DURATION);
  EXPECT_EQ(infoManager.TranslateString("System.ResourceSamplingDuration"),
            SYSTEM_RESOURCE_SAMPLING_DURATION);
  EXPECT_EQ(infoManager.TranslateString("System.CpuUsage"), SYSTEM_CPU_USAGE);
  EXPECT_EQ(infoManager.TranslateString("System.CpuUsageTotal"), SYSTEM_CPU_USAGE_TOTAL);
}

namespace
{
class RefreshRateTestContext : public CGraphicContext
{
public:
  void SelectResolution(RESOLUTION resolution) { UpdateInternalStateWithResolution(resolution); }
  void SelectStereoMode(RenderStereoMode mode) { m_stereoMode = mode; }
};

class ScopedDesktopRefreshRate
{
public:
  ScopedDesktopRefreshRate()
    : m_previous(CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP).fRefreshRate)
  {
  }
  ~ScopedDesktopRefreshRate() { Set(m_previous); }
  void Set(float rate)
  {
    CDisplaySettings::GetInstance().GetResolutionInfo(RES_DESKTOP).fRefreshRate = rate;
  }

private:
  const float m_previous;
};
} // namespace

TEST(TestGraphicContextFPS, ScalarReadTracksResolutionAndStereoChanges)
{
  ScopedDesktopRefreshRate rate;
  RefreshRateTestContext context;
  rate.Set(144.0f);
  context.SelectResolution(RES_DESKTOP);
  for (auto mode : {RenderStereoMode::OFF, RenderStereoMode::SPLIT_HORIZONTAL,
                    RenderStereoMode::SPLIT_VERTICAL})
  {
    context.SelectStereoMode(mode);
    EXPECT_FLOAT_EQ(context.GetFPS(), context.GetResInfo().fRefreshRate);
    EXPECT_FLOAT_EQ(context.GetFPS(), 144.0f);
  }
  rate.Set(23.976f);
  EXPECT_FLOAT_EQ(context.GetFPS(), 23.976f);
  EXPECT_FLOAT_EQ(CDisplaySettings::GetInstance().GetResolutionRefreshRate(RES_DESKTOP), 23.976f);
}

TEST(TestGraphicContextFPS, OverridesAndFallbackPreserveExistingSemantics)
{
  ScopedDesktopRefreshRate rate;
  RefreshRateTestContext context;
  context.SetFPS(120.0f);
  EXPECT_FLOAT_EQ(context.GetFPS(), 60.0f); // No selected resolution.
  rate.Set(144.0f);
  context.SelectResolution(RES_DESKTOP); // Selection clears the override.
  EXPECT_FLOAT_EQ(context.GetFPS(), 144.0f);
  context.SetFPS(24.0f);
  EXPECT_FLOAT_EQ(context.GetFPS(), 24.0f);
  context.SetFPS(-1.0f);
  EXPECT_FLOAT_EQ(context.GetFPS(), 60.0f);
  context.SetFPS(std::numeric_limits<float>::quiet_NaN());
  EXPECT_FLOAT_EQ(context.GetFPS(), 60.0f);
  context.SetFPS(0.0f);
  EXPECT_FLOAT_EQ(context.GetFPS(), 144.0f);
  for (float refresh : {0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN()})
  {
    rate.Set(refresh);
    EXPECT_FLOAT_EQ(context.GetFPS(), 60.0f);
  }
}

TEST(TestGraphicContextFPS, InvalidCatalogueLookupPreservesFallback)
{
  auto& settings = CDisplaySettings::GetInstance();
  EXPECT_FLOAT_EQ(settings.GetResolutionRefreshRate(RES_INVALID), 0.0f);
  if (settings.ResolutionInfoSize() == static_cast<size_t>(RES_CUSTOM))
  {
    EXPECT_FLOAT_EQ(settings.GetResolutionRefreshRate(RES_CUSTOM), 0.0f);
    RefreshRateTestContext context;
    context.SelectResolution(RES_CUSTOM);
    EXPECT_FLOAT_EQ(context.GetFPS(), 60.0f);
    context.SetFPS(50.0f);
    EXPECT_FLOAT_EQ(context.GetFPS(), 50.0f);
  }
}


namespace
{
class MultiInfoTestProvider : public CGUIInfoProvider
{
public:
  explicit MultiInfoTestProvider(CGUIInfoManager& manager) : m_manager(manager) {}

  bool InitCurrentItem(CFileItem*) override { return false; }
  bool GetInt(int&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }
  bool GetBool(bool&, const CGUIListItem*, int, const CGUIInfo&) const override { return false; }

  bool GetLabel(std::string& value,
                const CFileItem*,
                int contextWindow,
                const CGUIInfo& info,
                std::string*) const override
  {
    if (info.GetInfo() == SYSTEM_ADDON_TITLE)
    {
      value = info.GetData3();
      return true;
    }
    if (info.GetInfo() != MUSICPLAYER_PROPERTY)
      return false;

    if (m_checkReentry && !m_outer)
    {
      m_outer = &info;
      const std::string property = info.GetData3();
      // Grow the registry while the original definition is in use. Neither
      // append nor nested evaluation may replace or invalidate that definition.
      for (int i = 0; i < 512; ++i)
        EXPECT_GT(m_manager.TranslateString("Integer.ValueOf(" + std::to_string(i) + ")"), 0);
      EXPECT_EQ(m_manager.GetLabel(m_propertyId, contextWindow), m_value);
      EXPECT_EQ(info.GetData3(), property);
      m_outer = nullptr;
    }
    else if (m_outer)
    {
      EXPECT_EQ(&info, m_outer);
      m_observedReentry = true;
    }
    value = m_value;
    return true;
  }

  int m_propertyId{0};
  bool m_checkReentry{false};
  mutable bool m_observedReentry{false};
  std::string m_value{"plugin.video.first"};

private:
  CGUIInfoManager& m_manager;
  mutable const CGUIInfo* m_outer{nullptr};
};
} // namespace

TEST(TestMultiInfoEvaluation, RegisteredDefinitionSurvivesAppendAndNestedLookup)
{
  CGUIInfoManager manager;
  MultiInfoTestProvider provider(manager);
  manager.GetInfoProviders().RegisterProvider(&provider, false);
  const std::string expression = "MusicPlayer.Property(a-long-multi-info-property-name)";
  provider.m_propertyId = manager.TranslateString(expression);
  ASSERT_GE(provider.m_propertyId, MULTI_INFO_START);
  provider.m_checkReentry = true;
  EXPECT_EQ(manager.GetLabel(provider.m_propertyId, 0), provider.m_value);
  EXPECT_TRUE(provider.m_observedReentry);
  provider.m_checkReentry = false;
  manager.Clear();
  EXPECT_EQ(manager.TranslateString(expression), provider.m_propertyId);
  EXPECT_EQ(manager.GetLabel(provider.m_propertyId, 0), provider.m_value);
  manager.GetInfoProviders().UnregisterProvider(&provider);
}

TEST(TestMultiInfoEvaluation, DynamicAddonLabelResolvesWithoutChangingDefinition)
{
  CGUIInfoManager manager;
  MultiInfoTestProvider provider(manager);
  manager.GetInfoProviders().RegisterProvider(&provider, false);
  const std::string expression = "System.AddonTitle(MusicPlayer.Property(addon-id))";
  const int id = manager.TranslateString(expression);
  ASSERT_GE(id, MULTI_INFO_START);
  EXPECT_EQ(manager.GetLabel(id, 0), "plugin.video.first");
  provider.m_value = "plugin.video.second";
  EXPECT_EQ(manager.GetLabel(id, 0), "plugin.video.second");
  EXPECT_EQ(manager.TranslateString(expression), id);
  manager.GetInfoProviders().UnregisterProvider(&provider);
}

TEST(TestMultiInfoEvaluation, IntegerLookupAndRegistrationIdentityRemainStable)
{
  CGUIInfoManager manager;
  const int id = manager.TranslateString("Integer.ValueOf(12345)");
  ASSERT_GE(id, MULTI_INFO_START);
  int value = 0;
  ASSERT_TRUE(manager.GetInt(value, id, 0));
  EXPECT_EQ(value, 12345);
  for (int i = 0; i < 512; ++i)
    EXPECT_NE(manager.TranslateString("Integer.ValueOf(" + std::to_string(i) + ")"), id);
  EXPECT_EQ(manager.TranslateString("Integer.ValueOf(12345)"), id);
  ASSERT_TRUE(manager.GetInt(value, id, 0));
  EXPECT_EQ(value, 12345);
}
