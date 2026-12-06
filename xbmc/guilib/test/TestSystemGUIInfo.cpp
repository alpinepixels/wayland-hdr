/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIInfoManager.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "settings/DisplaySettings.h"
#include "windowing/GraphicContext.h"

#include <gtest/gtest.h>

#include <limits>
#include <utility>

using namespace KODI::GUILIB::GUIINFO;

TEST(TestSystemGUIInfo, TranslatesHDRGUICompositeCondition)
{
  CGUIInfoManager infoManager;

  EXPECT_EQ(infoManager.TranslateString("System.IsHDRGUIComposite"),
            SYSTEM_IS_HDR_GUI_COMPOSITE);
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
