/*
 *  Copyright (C) 2012-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/guiinfo/SystemGUIInfo.h"
#include "guilib/GUIProcessingObservation.h"
#include "guilib/GUIUtils.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIPassword.h"
#include "LangInfo.h"
#include "ServiceBroker.h"
#include "addons/AddonManager.h"
#include "addons/addoninfo/AddonType.h"
#include "application/AppParams.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPowerHandling.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoHelper.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "powermanagement/PowerManager.h"
#include "profiles/ProfileManager.h"
#include "rendering/RenderSystem.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/MediaSettings.h"
#include "settings/SettingUtils.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include <typeinfo>
#include "storage/MediaManager.h"
#include "storage/discs/IDiscDriveHandler.h"
#include "utils/AlarmClock.h"
#include "utils/CPUInfo.h"
#include "utils/GpuTelemetryService.h"
#include "utils/ResourceTelemetry.h"
#include "utils/GpuInfo.h"
#include "utils/GpuTelemetryService.h"
#include "utils/GpuTelemetryStore.h"
#include "utils/GpuTelemetryFormatting.h"
#include "utils/HDRCapabilities.h"
#include "utils/MemUtils.h"
#include "utils/StringUtils.h"
#include "utils/SystemInfo.h"
#include "utils/TimeUtils.h"
#include "windowing/WinSystem.h"
#include "windows/GUIMediaWindow.h"

#include <climits>
#include <cmath>
#include <chrono>
#include <optional>

using namespace KODI::GUILIB;
using namespace KODI::GUILIB::GUIINFO;

namespace
{
std::shared_ptr<const KODI::UTILS::GpuTelemetrySnapshot> CurrentGpuTelemetry()
{
  using namespace KODI::UTILS;
  GpuTelemetrySamplingService::GetInstance().TouchDemand(GpuTelemetryDemandSource::SYSTEM);
  return GpuTelemetryStore::GetInstance().GetCurrentSnapshot(
      GpuTelemetrySnapshot::Clock::now(), std::chrono::seconds(3));
}

template<typename T, typename Formatter>
std::string FormatGpuMeasurement(const KODI::UTILS::GpuMeasurement<T>& measurement,
                                Formatter formatter)
{
  return measurement.IsAvailable() ? formatter(*measurement.value) : std::string{};
}

std::optional<bool> InvariantPlatformValue(uint32_t info)
{
  switch (info)
  {
    case SYSTEM_PLATFORM_LINUX:
#if defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
      return true;
#else
      return false;
#endif
    case SYSTEM_PLATFORM_WINDOWS:
#ifdef TARGET_WINDOWS
      return true;
#else
      return false;
#endif
    case SYSTEM_PLATFORM_UWP:
#ifdef TARGET_WINDOWS_STORE
      return true;
#else
      return false;
#endif
    case SYSTEM_PLATFORM_DARWIN:
#ifdef TARGET_DARWIN
      return true;
#else
      return false;
#endif
    case SYSTEM_PLATFORM_DARWIN_OSX:
#ifdef TARGET_DARWIN_OSX
      return true;
#else
      return false;
#endif
    case SYSTEM_PLATFORM_DARWIN_IOS:
#ifdef TARGET_DARWIN_IOS
      return true;
#else
      return false;
#endif
    case SYSTEM_PLATFORM_DARWIN_TVOS:
#ifdef TARGET_DARWIN_TVOS
      return true;
#else
      return false;
#endif
    case SYSTEM_PLATFORM_ANDROID:
#ifdef TARGET_ANDROID
      return true;
#else
      return false;
#endif
    case SYSTEM_PLATFORM_WEBOS:
#ifdef TARGET_WEBOS
      return true;
#else
      return false;
#endif
    default: return std::nullopt;
  }
}

int GpuMeasurementInteger(const KODI::UTILS::GpuMeasurement<double>& measurement)
{
  return measurement.IsAvailable() ? static_cast<int>(std::lround(*measurement.value)) : 0;
}

template<typename T>
std::optional<long double> ResourceStatValue(
    const KODI::UTILS::TelemetryStatisticsSnapshot<T>& stat,
    uint32_t info,
    std::chrono::steady_clock::duration maximumCurrentAge = std::chrono::seconds(3))
{
  if (info == SYSTEM_RESOURCE_CURRENT || info == SYSTEM_RESOURCE_GRID_CURRENT)
  {
    const auto now = std::chrono::steady_clock::now();
    if (const auto deadline = KODI::UTILS::TelemetryCurrentTransitionDeadline(
            stat, now, maximumCurrentAge))
      GUIProcessingObservationScope::ObserveDeadline(*deadline);
    if (!stat.current || now < stat.current->sampledAt ||
        now - stat.current->sampledAt > maximumCurrentAge)
      return std::nullopt;
    return static_cast<long double>(stat.current->value);
  }
  if (info == SYSTEM_RESOURCE_MINIMUM || info == SYSTEM_RESOURCE_GRID_MINIMUM)
    return stat.minimum ? std::optional<long double>{static_cast<long double>(stat.minimum->value)}
                        : std::nullopt;
  if (info == SYSTEM_RESOURCE_MAXIMUM || info == SYSTEM_RESOURCE_GRID_MAXIMUM)
    return stat.maximum ? std::optional<long double>{static_cast<long double>(stat.maximum->value)}
                        : std::nullopt;
  return stat.average;
}

std::optional<long double> ResourceStatValue(const KODI::UTILS::ResourceTelemetrySnapshot& snapshot,
                                             uint32_t info,
                                             const std::string& metric)
{
  using namespace KODI::UTILS;
  if ((info == SYSTEM_RESOURCE_CURRENT || info == SYSTEM_RESOURCE_GRID_CURRENT) &&
      (StringUtils::EqualsNoCase(metric, "gpu") ||
       StringUtils::EqualsNoCase(metric, "gpumemory") ||
       StringUtils::EqualsNoCase(metric, "gputemperature") ||
       StringUtils::EqualsNoCase(metric, "gpupower") ||
       StringUtils::EqualsNoCase(metric, "kodigraphics") ||
       StringUtils::EqualsNoCase(metric, "kodivideo")))
  {
    const auto currentAuthority = GpuTelemetryStore::GetInstance().GetDeviceAuthority(
        GUIProcessingObservationScope::IsInformationCandidate());
    if (!snapshot.gpuAuthority || !currentAuthority || *snapshot.gpuAuthority != *currentAuthority)
      return std::nullopt;
  }
  if (StringUtils::EqualsNoCase(metric, "fps"))
    return ResourceStatValue(snapshot.guiFramesPerSecond, info);
  if (StringUtils::EqualsNoCase(metric, "videofps"))
    return ResourceStatValue(snapshot.presentedVideoFramesPerSecond, info);
  if (StringUtils::EqualsNoCase(metric, "ram"))
    return ResourceStatValue(snapshot.systemMemoryUtilisationPercent, info);
  if (StringUtils::EqualsNoCase(metric, "cpu"))
    return ResourceStatValue(snapshot.cpuUtilisationPercent, info);
  if (StringUtils::EqualsNoCase(metric, "cputemperature"))
    return ResourceStatValue(snapshot.cpuTemperatureCelsius, info, std::chrono::seconds(120));
  if (StringUtils::EqualsNoCase(metric, "gpu"))
    return ResourceStatValue(snapshot.gpuUtilisationPercent, info);
  if (StringUtils::EqualsNoCase(metric, "gpumemory"))
    return ResourceStatValue(snapshot.gpuMemoryUtilisationPercent, info);
  if (StringUtils::EqualsNoCase(metric, "gputemperature"))
    return ResourceStatValue(snapshot.gpuTemperatureCelsius, info,
                             snapshot.gpuTemperatureSource == ResourceGpuTemperatureSource::LEGACY
                                 ? std::chrono::seconds(65)
                                 : std::chrono::seconds(6));
  if (StringUtils::EqualsNoCase(metric, "gpupower"))
    return ResourceStatValue(snapshot.gpuPowerWatts, info);
  if (StringUtils::EqualsNoCase(metric, "kodigraphics"))
    return ResourceStatValue(snapshot.kodiGraphicsUtilisationPercent, info);
  if (StringUtils::EqualsNoCase(metric, "kodivideo"))
    return ResourceStatValue(snapshot.kodiVideoUtilisationPercent, info);
  return std::nullopt;
}

bool HasResourceStat(const KODI::UTILS::ResourceTelemetrySnapshot& snapshot,
                     const std::string& metric)
{
  using namespace KODI::UTILS;
  if (StringUtils::EqualsNoCase(metric, "fps"))
    return snapshot.guiFramesPerSecond.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "videofps"))
    return snapshot.presentedVideoFramesPerSecond.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "ram"))
    return snapshot.systemMemoryUtilisationPercent.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "cpu"))
    return snapshot.cpuUtilisationPercent.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "cputemperature"))
    return snapshot.cpuTemperatureCelsius.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "gpu"))
    return snapshot.gpuUtilisationPercent.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "gpumemory"))
    return snapshot.gpuMemoryUtilisationPercent.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "gputemperature"))
    return snapshot.gpuTemperatureCelsius.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "gpupower"))
    return snapshot.gpuPowerWatts.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "kodigraphics"))
    return snapshot.kodiGraphicsUtilisationPercent.HasHistory();
  if (StringUtils::EqualsNoCase(metric, "kodivideo"))
    return snapshot.kodiVideoUtilisationPercent.HasHistory();
  return false;
}

std::string FormatResourceStat(double value, const std::string& metric, bool wholeUnits)
{
  if (StringUtils::EqualsNoCase(metric, "cputemperature") ||
      StringUtils::EqualsNoCase(metric, "gputemperature"))
    return g_langInfo.GetTemperatureAsString(CTemperature::CreateFromCelsius(value));
  if (StringUtils::EqualsNoCase(metric, "gpupower"))
    return StringUtils::Format(wholeUnits ? "{:.0f} W" : "{:.1f} W", value);
  if (StringUtils::EqualsNoCase(metric, "fps"))
    return StringUtils::Format("{:.0f} fps", value);
  if (StringUtils::EqualsNoCase(metric, "videofps"))
    return StringUtils::Format("{:.1f} fps", value);
  return StringUtils::Format(wholeUnits ? "{:.0f}%" : "{:.1f}%", value);
}

bool IsResourceGridLabel(uint32_t info)
{
  return info == SYSTEM_RESOURCE_GRID_CURRENT || info == SYSTEM_RESOURCE_GRID_MINIMUM ||
         info == SYSTEM_RESOURCE_GRID_AVERAGE || info == SYSTEM_RESOURCE_GRID_MAXIMUM;
}

bool IsResourceCurrentLabel(uint32_t info)
{
  return info == SYSTEM_RESOURCE_CURRENT || info == SYSTEM_RESOURCE_GRID_CURRENT;
}

std::optional<CTemperature> CurrentNativeGpuTemperature(const CGPUInfo* gpuInfo)
{
  if (gpuInfo && gpuInfo->HasCustomTemperatureCommandConfigured())
    return std::nullopt;

  const auto snapshot = CurrentGpuTelemetry();
  if (!snapshot || !snapshot->temperatureCelsius.IsAvailable())
    return std::nullopt;

  return CTemperature::CreateFromCelsius(*snapshot->temperatureCelsius.value);
}

} // namespace

std::optional<bool> CSystemGUIInfo::EvaluateInvariantPlatformCondition(std::string_view condition)
{
  constexpr std::pair<std::string_view, uint32_t> conditions[] = {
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
  for (const auto& [name, info] : conditions)
  {
    if (StringUtils::EqualsNoCase(condition, name))
      return InvariantPlatformValue(info);
  }
  return std::nullopt;
}

CSystemGUIInfo::CSystemGUIInfo()
  : m_gpuInfo(CGPUInfo::GetGPUInfo()),
    m_lastSysHeatInfoTime(-SYSTEM_HEAT_UPDATE_INTERVAL)
{
  KODI::UTILS::GpuTelemetrySamplingService::GetInstance().SetGpuTemperatureCommandConfigured(
      m_gpuInfo && m_gpuInfo->HasCustomTemperatureCommandConfigured());
}

std::shared_ptr<const KODI::UTILS::ResourceTelemetrySnapshot>
CSystemGUIInfo::GetResourceTelemetrySnapshot() const
{
  using namespace KODI::UTILS;
  if (GUIProcessingObservationScope::IsInformationCandidate())
  {
    return GUIProcessingObservationScope::ResourceSnapshotForTraversal([]
    {
      GpuTelemetrySamplingService::GetInstance().TouchDemand(GpuTelemetryDemandSource::SYSTEM);
      return ResourceTelemetryStore::GetInstance().AcquireGuiSnapshot();
    });
  }

  const auto frame = CTimeUtils::GetFrameTime();
  const bool newFrame = !m_resourceSnapshotFrame || *m_resourceSnapshotFrame != frame;
  // Unobserved readers retain the existing frame cache and demand behaviour.
  GpuTelemetrySamplingService::GetInstance().TouchDemand(GpuTelemetryDemandSource::SYSTEM);
  if (newFrame || !m_resourceSnapshot)
  {
    m_resourceSnapshot = ResourceTelemetryStore::GetInstance().GetSnapshot();
    m_resourceSnapshotFrame = frame;
  }
  return m_resourceSnapshot;
}

bool CSystemGUIInfo::ObserveResourceInformation(const CGUIInfo& info) const
{
  using namespace KODI::UTILS;
  if (!GUIProcessingObservationScope::IsInformationCandidate())
    return false;

  const auto id = info.GetInfo();
  const auto& metric = info.GetData3();
  const bool resourceStatistic =
      id == SYSTEM_RESOURCE_CURRENT || id == SYSTEM_RESOURCE_MINIMUM ||
      id == SYSTEM_RESOURCE_AVERAGE || id == SYSTEM_RESOURCE_MAXIMUM ||
      id == SYSTEM_RESOURCE_GRID_CURRENT || id == SYSTEM_RESOURCE_GRID_MINIMUM ||
      id == SYSTEM_RESOURCE_GRID_AVERAGE || id == SYSTEM_RESOURCE_GRID_MAXIMUM ||
      id == SYSTEM_HAS_RESOURCE_STATISTIC;
  const bool snapshotLabel = id == SYSTEM_RESOURCE_MONITORING_DURATION ||
                             id == SYSTEM_RESOURCE_SAMPLING_DURATION ||
                             id == SYSTEM_GPU_USAGE_LABEL;
  if (!resourceStatistic && !snapshotLabel)
    return false;
  const bool ordinaryMetric = StringUtils::EqualsNoCase(metric, "fps") ||
      StringUtils::EqualsNoCase(metric, "videofps") ||
      StringUtils::EqualsNoCase(metric, "ram") || StringUtils::EqualsNoCase(metric, "cpu") ||
      StringUtils::EqualsNoCase(metric, "cputemperature");
  const bool gpuMetric = StringUtils::EqualsNoCase(metric, "gpu") ||
      StringUtils::EqualsNoCase(metric, "gpumemory") ||
      StringUtils::EqualsNoCase(metric, "gputemperature") ||
      StringUtils::EqualsNoCase(metric, "gpupower") ||
      StringUtils::EqualsNoCase(metric, "kodigraphics") ||
      StringUtils::EqualsNoCase(metric, "kodivideo");
  // All current GPU resource reads observe device authority atomically with
  // the lookup above. Native temperature uses the same publication and age
  // contract. The legacy command still requires independent GUI servicing.
  const bool legacyTemperature =
      IsResourceCurrentLabel(id) && StringUtils::EqualsNoCase(metric, "gputemperature") &&
      m_gpuInfo && m_gpuInfo->HasCustomTemperatureCommandConfigured();
  const bool qualified =
      (resourceStatistic && (ordinaryMetric || (gpuMetric && !legacyTemperature))) ||
      snapshotLabel;
  // The acquisition already established publication authority. Rechecking the
  // store here would reject a valid read when a newer publication races this
  // traversal, even though that publication already owes a GUI wake.
  if (!qualified || !GUIProcessingObservationScope::HasResourceSnapshotObservation())
    return false;

  // The publication wake handles actual changes immediately. Bound availability
  // and demand renewal by the sampler's existing cadence, including a missing
  // snapshot or a worker that could not start. This is not a new timer/thread.
  GUIProcessingObservationScope::ObserveDeadline(
      std::chrono::steady_clock::now() + GpuTelemetrySamplingService::SAMPLE_INTERVAL);
  return true;
}

bool CSystemGUIInfo::ObserveDisplayInformation(const CGUIInfo& info) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate() ||
      info.GetInfo() != SYSTEM_SCREEN_RESOLUTION)
    return false;

  // SYSTEM_SCREEN_RESOLUTION reads the active graphics context directly. The
  // central resolution owner publishes effective changes through GUI_STATE.
  return CServiceBroker::GetWinSystem() != nullptr;
}

bool CSystemGUIInfo::ObserveClockInformation(const CGUIInfo& info) const
{
  if (!GUIProcessingObservationScope::IsInformationCandidate())
    return false;

  switch (info.GetInfo())
  {
    case SYSTEM_TIME:
      GUIProcessingObservationScope::ObserveNextWallClockSecond();
      return true;
    case SYSTEM_DATE:
      GUIProcessingObservationScope::ObserveNextLocalMidnight();
      return true;
    case SYSTEM_UPTIME:
    case SYSTEM_TOTALUPTIME:
    case SYSTEM_IDLE_TIME:
      GUIProcessingObservationScope::ObserveNextWallClockSecond();
      return true;
    default:
      return false;
  }
}

bool CSystemGUIInfo::ObserveAlarmPosition(const CGUIInfo& info) const
{
  return ObserveAlarmPosition(info, g_alarmClock);
}

bool CSystemGUIInfo::ObserveAlarmPosition(const CGUIInfo& info, const CAlarmClock& alarm) const
{
  return GUIProcessingObservationScope::IsInformationCandidate() &&
         info.GetInfo() == SYSTEM_ALARM_POS && !alarm.HasAlarm("shutdowntimer");
}

std::string CSystemGUIInfo::GetSystemHeatInfo(int info) const
{
  KODI::UTILS::GpuTelemetrySamplingService::GetInstance().SetGpuTemperatureCommandConfigured(
      m_gpuInfo && m_gpuInfo->HasCustomTemperatureCommandConfigured());
  if (CTimeUtils::GetFrameTime() - m_lastSysHeatInfoTime >= SYSTEM_HEAT_UPDATE_INTERVAL)
  {
    m_lastSysHeatInfoTime = CTimeUtils::GetFrameTime();
    CServiceBroker::GetCPUInfo()->GetTemperature(m_cpuTemp);
    if (m_gpuInfo)
    {
      m_gpuInfo->GetTemperature(m_gpuTemp);
      if (m_gpuInfo->HasCustomTemperatureCommandConfigured() && m_gpuTemp.IsValid())
      {
        KODI::UTILS::GpuTelemetrySamplingService::GetInstance().PublishLegacyGpuTemperature(
            m_gpuTemp.ToCelsius(), std::chrono::steady_clock::now());
      }
    }
  }

  std::string text;
  switch (info)
  {
    case SYSTEM_CPU_TEMPERATURE:
      return m_cpuTemp.IsValid() ? g_langInfo.GetTemperatureAsString(m_cpuTemp)
                                 : CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
                                       10005); // Not available
    case SYSTEM_GPU_TEMPERATURE:
      if (const auto nativeTemperature = CurrentNativeGpuTemperature(m_gpuInfo.get()))
        return g_langInfo.GetTemperatureAsString(*nativeTemperature);
      return m_gpuTemp.IsValid()
                 ? g_langInfo.GetTemperatureAsString(m_gpuTemp)
                 : CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(10005);
    case SYSTEM_FAN_SPEED:
      text = StringUtils::Format("{}%", m_fanSpeed * 2);
      break;
    case SYSTEM_CPU_USAGE_TOTAL:
      if (CServiceBroker::GetCPUInfo()->SupportsCPUUsage())
        text = StringUtils::Format("{}%", CServiceBroker::GetCPUInfo()->GetUsedPercentage());
      else
        text = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
            10005); // Not available
      break;
    case SYSTEM_CPU_USAGE:
      if (CServiceBroker::GetCPUInfo()->SupportsCPUUsage())
#if defined(TARGET_DARWIN) || defined(TARGET_WINDOWS)
        text = StringUtils::Format("{}%", CServiceBroker::GetCPUInfo()->GetUsedPercentage());
#else
        text = CServiceBroker::GetCPUInfo()->GetCoresUsageString();
#endif
      else
        text = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
            10005); // Not available
      break;
    default:
      break;
  }
  return text;
}

void CSystemGUIInfo::UpdateFPS()
{
  m_frameCounter++;
  unsigned int curTime = CTimeUtils::GetFrameTime();

  auto fTimeSpan{static_cast<float>(curTime - m_lastFPSTime)};
  if (fTimeSpan >= 1000.0f)
  {
    const auto representedDuration = std::chrono::milliseconds(curTime - m_lastFPSTime);
    fTimeSpan /= 1000.0f;
    m_fps = m_frameCounter / fTimeSpan;
    KODI::UTILS::GpuTelemetrySamplingService::GetInstance().PublishGuiFrameRate(
        m_fps, representedDuration);
    m_lastFPSTime = curTime;
    m_frameCounter = 0;
  }
}

bool CSystemGUIInfo::InitCurrentItem(CFileItem* item)
{
  return false;
}

bool CSystemGUIInfo::GetLabel(std::string& value,
                              const CFileItem* item,
                              int contextWindow,
                              const CGUIInfo& info,
                              std::string* fallback) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // SYSTEM_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case SYSTEM_TIME:
    {
      GUIProcessingObservationScope::ObserveNextWallClockSecond();
      value = CDateTime::GetCurrentDateTime().GetAsLocalizedTime(
          static_cast<TIME_FORMAT>(info.GetData1()));
      return true;
    }
    case SYSTEM_RESOURCE_CURRENT:
    case SYSTEM_RESOURCE_MINIMUM:
    case SYSTEM_RESOURCE_AVERAGE:
    case SYSTEM_RESOURCE_MAXIMUM:
    case SYSTEM_RESOURCE_GRID_CURRENT:
    case SYSTEM_RESOURCE_GRID_MINIMUM:
    case SYSTEM_RESOURCE_GRID_AVERAGE:
    case SYSTEM_RESOURCE_GRID_MAXIMUM:
    {
      if (IsResourceCurrentLabel(info.GetInfo()) &&
          StringUtils::EqualsNoCase(info.GetData3(), "gputemperature"))
      {
        const bool customCommand = m_gpuInfo && m_gpuInfo->HasCustomTemperatureCommandConfigured();
        KODI::UTILS::GpuTelemetrySamplingService::GetInstance().SetGpuTemperatureCommandConfigured(
            customCommand);
        if (customCommand)
          static_cast<void>(GetSystemHeatInfo(SYSTEM_GPU_TEMPERATURE));
      }
      const auto snapshot = GetResourceTelemetrySnapshot();
      if (!snapshot)
      {
        if (IsResourceGridLabel(info.GetInfo()))
          value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(10006);
        return true;
      }
      const auto number = ResourceStatValue(*snapshot, info.GetInfo(), info.GetData3());
      if (!number)
      {
        if (IsResourceGridLabel(info.GetInfo()))
        {
          value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(10006);
          return true;
        }
        if (IsResourceCurrentLabel(info.GetInfo()) &&
            StringUtils::EqualsNoCase(info.GetData3(), "gputemperature"))
        {
          const auto expected = m_gpuInfo && m_gpuInfo->HasCustomTemperatureCommandConfigured()
                                    ? KODI::UTILS::ResourceGpuTemperatureSource::LEGACY
                                    : KODI::UTILS::ResourceGpuTemperatureSource::NATIVE;
          if (snapshot->gpuTemperatureSource != expected)
          {
            value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(10005);
            return true;
          }
        }
        if (IsResourceCurrentLabel(info.GetInfo()) &&
            HasResourceStat(*snapshot, info.GetData3()))
          value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(10005);
        return true;
      }
      value = FormatResourceStat(static_cast<double>(*number), info.GetData3(),
                                 IsResourceGridLabel(info.GetInfo()));
      return true;
    }
    case SYSTEM_RESOURCE_MONITORING_DURATION:
    {
      const auto snapshot = GetResourceTelemetrySnapshot();
      if (!snapshot || !snapshot->playbackSession)
        return true;
      const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                               snapshot->monitoringDuration)
                               .count();
      value = StringUtils::SecondsToTimeString(static_cast<int>(std::min<int64_t>(seconds, INT_MAX)));
      return true;
    }
    case SYSTEM_RESOURCE_SAMPLING_DURATION:
    {
      const auto snapshot = GetResourceTelemetrySnapshot();
      if (snapshot && snapshot->hasSamplingObservation)
        value = StringUtils::Format("{:.2f} ms", std::chrono::duration<double, std::milli>(
                                                     snapshot->samplingExecutionDuration)
                                                     .count());
      return true;
    }
    case SYSTEM_DATE:
      GUIProcessingObservationScope::ObserveNextLocalMidnight();
      if (info.GetData3().empty())
        value = CDateTime::GetCurrentDateTime().GetAsLocalizedDate(true);
      else
        value = CDateTime::GetCurrentDateTime().GetAsLocalizedDate(info.GetData3());
      return true;
    case SYSTEM_FREE_SPACE:
    case SYSTEM_USED_SPACE:
    case SYSTEM_TOTAL_SPACE:
    case SYSTEM_FREE_SPACE_PERCENT:
    case SYSTEM_USED_SPACE_PERCENT:
      value = g_sysinfo.GetHddSpaceInfo(info.GetInfo());
      return true;
    case SYSTEM_CPU_TEMPERATURE:
    case SYSTEM_GPU_TEMPERATURE:
    case SYSTEM_FAN_SPEED:
    case SYSTEM_CPU_USAGE:
    case SYSTEM_CPU_USAGE_TOTAL:
      value = GetSystemHeatInfo(info.GetInfo());
      return true;
    case SYSTEM_GPU_USAGE_LABEL:
    {
      const auto resource = GetResourceTelemetrySnapshot();
      const auto labelId = resource && resource->gpuUtilisationSemantics ==
                                           KODI::UTILS::GpuUtilisationSemantics::BUSIEST_ENGINE
                               ? 31625
                               : 31617;
      value = CGUIUtils::GetLocalizedString(labelId);
      return true;
    }
    case SYSTEM_GPU_DEVICE_NAME:
    case SYSTEM_GPU_USAGE:
    case SYSTEM_GPU_MEMORY_USAGE:
    case SYSTEM_GPU_MEMORY_USED:
    case SYSTEM_GPU_MEMORY_TOTAL:
    case SYSTEM_GPU_POWER:
    case SYSTEM_GPU_CLOCK:
    case SYSTEM_GPU_MEMORY_CLOCK:
    case SYSTEM_KODI_GPU_GRAPHICS_USAGE:
    case SYSTEM_KODI_GPU_VIDEO_ENGINE_USAGE:
    {
      using namespace KODI::UTILS;
      const auto snapshot = CurrentGpuTelemetry();
      if (!snapshot)
      {
        value.clear();
        return true;
      }
      switch (info.GetInfo())
      {
        case SYSTEM_GPU_DEVICE_NAME:
          value = FormatGpuMeasurement(snapshot->deviceName, [](const auto& v) { return v; });
          break;
        case SYSTEM_GPU_USAGE:
          value = FormatGpuMeasurement(snapshot->deviceGpuUtilisationPercent,
                                       FormatGpuPercent);
          break;
        case SYSTEM_GPU_MEMORY_USAGE:
          value = FormatGpuMeasurement(snapshot->vramUtilisationPercent,
                                       FormatGpuPercent);
          break;
        case SYSTEM_GPU_MEMORY_USED:
          value = FormatGpuMeasurement(snapshot->vramUsedBytes, FormatGpuMemoryMiB);
          break;
        case SYSTEM_GPU_MEMORY_TOTAL:
          value = FormatGpuMeasurement(snapshot->vramTotalBytes, FormatGpuMemoryMiB);
          break;
        case SYSTEM_GPU_POWER:
          value = FormatGpuMeasurement(snapshot->powerWatts,
                                       FormatGpuPowerWatts);
          break;
        case SYSTEM_GPU_CLOCK:
          value = FormatGpuMeasurement(snapshot->graphicsClockHertz, FormatGpuClockMHz);
          break;
        case SYSTEM_GPU_MEMORY_CLOCK:
          value = FormatGpuMeasurement(snapshot->memoryClockHertz, FormatGpuClockMHz);
          break;
        case SYSTEM_KODI_GPU_GRAPHICS_USAGE:
          value = FormatGpuMeasurement(snapshot->kodiGraphicsUtilisationPercent,
                                       FormatGpuPercent);
          break;
        case SYSTEM_KODI_GPU_VIDEO_ENGINE_USAGE:
          value = FormatGpuMeasurement(snapshot->kodiVideoEngineUtilisationPercent,
                                       FormatGpuPercent);
          break;
        default:
          break;
      }
      return true;
    }
    case SYSTEM_VIDEO_ENCODER_INFO:
    case NETWORK_IP_ADDRESS:
    case NETWORK_MAC_ADDRESS:
    case NETWORK_SUBNET_MASK:
    case NETWORK_GATEWAY_ADDRESS:
    case NETWORK_DNS1_ADDRESS:
    case NETWORK_DNS2_ADDRESS:
    case NETWORK_LINK_STATE:
    case SYSTEM_OS_VERSION_INFO:
    case SYSTEM_CPUFREQUENCY:
    case SYSTEM_INTERNET_STATE:
    case SYSTEM_BATTERY_LEVEL:
      value = g_sysinfo.GetInfo(info.GetInfo());
      return true;
    case SYSTEM_UPTIME:
    case SYSTEM_TOTALUPTIME:
      GUIProcessingObservationScope::ObserveNextWallClockSecond();
      value = g_sysinfo.GetInfo(info.GetInfo());
      return true;
    case SYSTEM_PRIVACY_POLICY:
      value = g_sysinfo.GetPrivacyPolicy();
      return true;
    case SYSTEM_SCREEN_RESOLUTION:
    {
      const auto winSystem = CServiceBroker::GetWinSystem();
      if (winSystem)
      {
        const RESOLUTION_INFO& resInfo = winSystem->GetGfxContext().GetResInfo();

        if (winSystem->IsFullScreen())
          value = StringUtils::Format(
              "{}x{} @ {:.2f} Hz - {}", resInfo.iScreenWidth, resInfo.iScreenHeight,
              resInfo.fRefreshRate,
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(244));
        else
          value = StringUtils::Format(
              "{}x{} - {}", resInfo.iScreenWidth, resInfo.iScreenHeight,
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(242));
      }
      else
      {
        value = "";
      }
      return true;
    }
    case SYSTEM_BUILD_VERSION_SHORT:
      value = CSysInfo::GetVersionShort();
      return true;
    case SYSTEM_BUILD_VERSION:
      value = CSysInfo::GetVersion();
      return true;
    case SYSTEM_BUILD_DATE:
      value = CSysInfo::GetBuildDate();
      return true;
    case SYSTEM_BUILD_VERSION_CODE:
      value = CSysInfo::GetVersionCode();
      return true;
    case SYSTEM_BUILD_VERSION_GIT:
      value = CSysInfo::GetVersionGit();
      return true;
    case SYSTEM_FREE_MEMORY:
    case SYSTEM_FREE_MEMORY_PERCENT:
    case SYSTEM_USED_MEMORY:
    case SYSTEM_USED_MEMORY_PERCENT:
    case SYSTEM_TOTAL_MEMORY:
    {
      KODI::MEMORY::MemoryStatus stat;
      KODI::MEMORY::GetMemoryStatus(&stat);
      int iMemPercentFree =
          100 -
          static_cast<int>(100.0f * (stat.totalPhys - stat.availPhys) / stat.totalPhys + 0.5f);
      int iMemPercentUsed = 100 - iMemPercentFree;

      if (info.GetInfo() == SYSTEM_FREE_MEMORY)
        value = StringUtils::Format("{}MB", static_cast<unsigned int>(stat.availPhys / MB));
      else if (info.GetInfo() == SYSTEM_FREE_MEMORY_PERCENT)
        value = StringUtils::Format("{}%", iMemPercentFree);
      else if (info.GetInfo() == SYSTEM_USED_MEMORY)
        value = StringUtils::Format(
            "{}MB", static_cast<unsigned int>((stat.totalPhys - stat.availPhys) / MB));
      else if (info.GetInfo() == SYSTEM_USED_MEMORY_PERCENT)
        value = StringUtils::Format("{}%", iMemPercentUsed);
      else if (info.GetInfo() == SYSTEM_TOTAL_MEMORY)
        value = StringUtils::Format("{}MB", static_cast<unsigned int>(stat.totalPhys / MB));
      return true;
    }
    case SYSTEM_SCREEN_MODE:
      value = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo().strMode;
      return true;
    case SYSTEM_SCREEN_WIDTH:
      value = StringUtils::Format(
          "{}", CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo().iScreenWidth);
      return true;
    case SYSTEM_SCREEN_HEIGHT:
      value = StringUtils::Format(
          "{}", CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo().iScreenHeight);
      return true;
    case SYSTEM_FPS:
      value = StringUtils::Format("{:02.2f}", m_fps);
      return true;
#ifdef HAS_OPTICAL_DRIVE
    case SYSTEM_DVD_LABEL:
      value = CServiceBroker::GetMediaManager().GetDiskLabel();
      return true;
#endif
    case SYSTEM_ALARM_POS:
      // Membership is published without reading the alarm worker's mutable
      // event map. An absent countdown is therefore both empty and safe to
      // report without entering GetRemaining().
      if (!g_alarmClock.HasAlarm("shutdowntimer"))
      {
        value.clear();
        return true;
      }
      if (g_alarmClock.GetRemaining("shutdowntimer") == 0.0)
        value.clear();
      else
      {
        double fTime = g_alarmClock.GetRemaining("shutdowntimer");
        if (fTime > 60.0)
          value = StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13213),
              g_alarmClock.GetRemaining("shutdowntimer") / 60.0);
        else
          value = StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13214),
              g_alarmClock.GetRemaining("shutdowntimer"));
      }
      return true;
    case SYSTEM_PROFILENAME:
      value = CServiceBroker::GetSettingsComponent()
                  ->GetProfileManager()
                  ->GetCurrentProfile()
                  .getName();
      return true;
    case SYSTEM_PROFILECOUNT:
      value = StringUtils::Format(
          "{0}",
          CServiceBroker::GetSettingsComponent()->GetProfileManager()->GetNumberOfProfiles());
      return true;
    case SYSTEM_PROFILEAUTOLOGIN:
    {
      const std::shared_ptr<CProfileManager> profileManager =
          CServiceBroker::GetSettingsComponent()->GetProfileManager();
      int iProfileId = profileManager->GetAutoLoginProfileId();
      if ((iProfileId < MASTER_PROFILE_ID) || !profileManager->GetProfileName(iProfileId, value))
        value = CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(
            37014); // Last used profile
      return true;
    }
    case SYSTEM_PROFILETHUMB:
    {
      const std::string& thumb = CServiceBroker::GetSettingsComponent()
                                     ->GetProfileManager()
                                     ->GetCurrentProfile()
                                     .getThumb();
      value = thumb.empty() ? "DefaultUser.png" : thumb;
      return true;
    }
    case SYSTEM_LANGUAGE:
      value = g_langInfo.GetEnglishLanguageName();
      return true;
    case SYSTEM_TEMPERATURE_UNITS:
      value = g_langInfo.GetTemperatureUnitString();
      return true;
    case SYSTEM_FRIENDLY_NAME:
      value = CSysInfo::GetDeviceName();
      return true;
    case SYSTEM_STEREOSCOPIC_MODE:
    {
      const auto setting = CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
          CSettings::SETTING_VIDEOSCREEN_STEREOSCOPICMODE);
      // Qualify the same object whose value is read, not a later lookup.
      if (!setting || typeid(*setting) != typeid(CSettingInt) ||
          setting->GetId() != CSettings::SETTING_VIDEOSCREEN_STEREOSCOPICMODE ||
          setting->IsReference())
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      value = std::to_string(setting && setting->GetType() == SettingType::Integer
                                 ? static_cast<const CSettingInt&>(*setting).GetValue()
                                 : 0);
      return true;
    }
    case SYSTEM_GET_CORE_USAGE:
      value = StringUtils::Format(
          "{:4.2f}",
          CServiceBroker::GetCPUInfo()->GetCoreInfo(std::stoi(info.GetData3())).m_usagePercent);
      return true;
    case SYSTEM_RENDER_VENDOR:
      value = CServiceBroker::GetRenderSystem()->GetRenderVendor();
      return true;
    case SYSTEM_RENDER_RENDERER:
      value = CServiceBroker::GetRenderSystem()->GetRenderRenderer();
      return true;
    case SYSTEM_RENDER_VERSION:
      value = CServiceBroker::GetRenderSystem()->GetRenderVersionString();
      return true;
    case SYSTEM_ADDON_UPDATE_COUNT:
      value = CServiceBroker::GetAddonMgr().GetLastAvailableUpdatesCountAsString();
      return true;
#if defined(TARGET_LINUX)
    case SYSTEM_PLATFORM_WINDOWING:
      value = CServiceBroker::GetWinSystem()->GetName();
      StringUtils::ToCapitalize(value);
      return true;
#endif
    case SYSTEM_SUPPORTED_HDR_TYPES:
    {
      if (CServiceBroker::GetWinSystem()->IsHDRDisplay())
      {
        // Assumes HDR10 minimum requirement for HDR
        std::string types = "HDR10";

        const CHDRCapabilities caps =
            CServiceBroker::GetWinSystem()->QueryDisplayCapabilities().capabilities;

        if (caps.SupportsHLG())
          types += ", HLG";
        if (caps.SupportsHDR10Plus())
          types += ", HDR10+";
        if (caps.SupportsDolbyVision())
          types += ", Dolby Vision";

        value = types;
      }

      return true;
    }

    case SYSTEM_LOCALE_REGION:
    {
      value = g_langInfo.GetCurrentRegion();
      return true;
    }

    case SYSTEM_LOCALE:
    {
      value = g_langInfo.GetRegionLocale();
      return true;
    }
    default:
      break;
  }
  return false;
}

bool CSystemGUIInfo::GetInt(int& value,
                            const CGUIListItem* gitem,
                            int contextWindow,
                            const CGUIInfo& info) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // SYSTEM_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case SYSTEM_RESOURCE_CURRENT:
    case SYSTEM_RESOURCE_MINIMUM:
    case SYSTEM_RESOURCE_AVERAGE:
    case SYSTEM_RESOURCE_MAXIMUM:
    case SYSTEM_RESOURCE_GRID_CURRENT:
    case SYSTEM_RESOURCE_GRID_MINIMUM:
    case SYSTEM_RESOURCE_GRID_AVERAGE:
    case SYSTEM_RESOURCE_GRID_MAXIMUM:
    {
      const auto snapshot = GetResourceTelemetrySnapshot();
      if (!snapshot || !snapshot->hasSamplingObservation)
        return false;
      const auto number = ResourceStatValue(*snapshot, info.GetInfo(), info.GetData3());
      if (!number)
        return false;
      value = static_cast<int>(std::llround(*number));
      return true;
    }
    case SYSTEM_RESOURCE_MONITORING_DURATION:
    {
      const auto snapshot = GetResourceTelemetrySnapshot();
      if (!snapshot || !snapshot->playbackSession)
        return false;
      value = static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(
                                   snapshot->monitoringDuration)
                                   .count());
      return true;
    }
    case SYSTEM_RESOURCE_SAMPLING_DURATION:
    {
      const auto snapshot = GetResourceTelemetrySnapshot();
      if (!snapshot)
        return false;
      value = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                   snapshot->samplingExecutionDuration)
                                   .count());
      return true;
    }
    case SYSTEM_FREE_MEMORY:
    case SYSTEM_USED_MEMORY:
    {
      KODI::MEMORY::MemoryStatus stat;
      KODI::MEMORY::GetMemoryStatus(&stat);
      const auto memPercentUsed{
          static_cast<int>(100.0f * (stat.totalPhys - stat.availPhys) / stat.totalPhys + 0.5f)};
      if (info.GetInfo() == SYSTEM_FREE_MEMORY)
        value = 100 - memPercentUsed;
      else
        value = memPercentUsed;
      return true;
    }
    case SYSTEM_FREE_SPACE:
    case SYSTEM_USED_SPACE:
    {
      g_sysinfo.GetHddSpaceInfo(value, info.GetInfo(), true);
      return true;
    }
    case SYSTEM_CPU_USAGE_TOTAL:
      if (!CServiceBroker::GetCPUInfo()->SupportsCPUUsage())
        return false;
      value = CServiceBroker::GetCPUInfo()->GetUsedPercentage();
      return true;
    case SYSTEM_CPU_USAGE:
      value = CServiceBroker::GetCPUInfo()->GetUsedPercentage();
      return true;
    case SYSTEM_GPU_USAGE:
    case SYSTEM_GPU_MEMORY_USAGE:
    case SYSTEM_KODI_GPU_GRAPHICS_USAGE:
    case SYSTEM_KODI_GPU_VIDEO_ENGINE_USAGE:
    {
      const auto snapshot = CurrentGpuTelemetry();
      if (!snapshot)
        return false;
      const KODI::UTILS::GpuMeasurement<double>* measurement = nullptr;
      if (info.GetInfo() == SYSTEM_GPU_USAGE)
        measurement = &snapshot->deviceGpuUtilisationPercent;
      else if (info.GetInfo() == SYSTEM_GPU_MEMORY_USAGE)
        measurement = &snapshot->vramUtilisationPercent;
      else if (info.GetInfo() == SYSTEM_KODI_GPU_GRAPHICS_USAGE)
        measurement = &snapshot->kodiGraphicsUtilisationPercent;
      else
        measurement = &snapshot->kodiVideoEngineUtilisationPercent;
      if (!measurement->IsAvailable())
        return false;
      value = GpuMeasurementInteger(*measurement);
      return true;
    }
    case SYSTEM_GPU_MEMORY_USED:
    case SYSTEM_GPU_MEMORY_TOTAL:
    {
      const auto snapshot = CurrentGpuTelemetry();
      if (!snapshot)
        return false;
      const auto& measurement = info.GetInfo() == SYSTEM_GPU_MEMORY_USED ? snapshot->vramUsedBytes
                                                                          : snapshot->vramTotalBytes;
      if (!measurement.IsAvailable() || *measurement.value / (1024 * 1024) > INT_MAX)
        return false;
      value = static_cast<int>(*measurement.value / (1024 * 1024));
      return true;
    }
    case SYSTEM_GPU_POWER:
    {
      const auto snapshot = CurrentGpuTelemetry();
      if (!snapshot || !snapshot->powerWatts.IsAvailable())
        return false;
      value = static_cast<int>(std::lround(*snapshot->powerWatts.value));
      return true;
    }
    case SYSTEM_GPU_CLOCK:
    case SYSTEM_GPU_MEMORY_CLOCK:
    {
      const auto snapshot = CurrentGpuTelemetry();
      if (!snapshot)
        return false;
      const auto& measurement = info.GetInfo() == SYSTEM_GPU_CLOCK ? snapshot->graphicsClockHertz
                                                                   : snapshot->memoryClockHertz;
      if (!measurement.IsAvailable() || *measurement.value / 1000000 > INT_MAX)
        return false;
      value = static_cast<int>(*measurement.value / 1000000);
      return true;
    }
    case SYSTEM_BATTERY_LEVEL:
      value = CServiceBroker::GetPowerManager().BatteryLevel();
      return true;
    default:
      break;
  }

  return false;
}

bool CSystemGUIInfo::GetBool(bool& value,
                             const CGUIListItem* gitem,
                             int contextWindow,
                             const CGUIInfo& info) const
{
  if (const auto platformValue = InvariantPlatformValue(info.GetInfo()))
  {
    value = *platformValue;
    return true;
  }
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // SYSTEM_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case SYSTEM_HAS_RESOURCE_STATISTIC:
    {
      const auto snapshot = GetResourceTelemetrySnapshot();
      value = snapshot && HasResourceStat(*snapshot, info.GetData3());
      return true;
    }
    case SYSTEM_ALWAYS_TRUE:
      value = true;
      return true;
    case SYSTEM_ALWAYS_FALSE:
      value = false;
      return true;
    case SYSTEM_HAS_GPU_DEVICE_NAME:
    case SYSTEM_HAS_GPU_TEMPERATURE:
    case SYSTEM_HAS_GPU_USAGE:
    case SYSTEM_HAS_GPU_MEMORY_USAGE:
    case SYSTEM_HAS_GPU_MEMORY_USED:
    case SYSTEM_HAS_GPU_MEMORY_TOTAL:
    case SYSTEM_HAS_GPU_POWER:
    case SYSTEM_HAS_GPU_CLOCK:
    case SYSTEM_HAS_GPU_MEMORY_CLOCK:
    case SYSTEM_HAS_KODI_GPU_GRAPHICS_USAGE:
    case SYSTEM_HAS_KODI_GPU_VIDEO_USAGE:
    {
      if (info.GetInfo() == SYSTEM_HAS_GPU_TEMPERATURE)
      {
        if (CurrentNativeGpuTemperature(m_gpuInfo.get()))
          value = true;
        else
        {
          static_cast<void>(GetSystemHeatInfo(SYSTEM_GPU_TEMPERATURE));
          value = m_gpuTemp.IsValid();
        }
        return true;
      }

      const auto snapshot = CurrentGpuTelemetry();
      if (!snapshot)
      {
        value = false;
        return true;
      }
      switch (info.GetInfo())
      {
        case SYSTEM_HAS_GPU_DEVICE_NAME: value = snapshot->deviceName.IsAvailable(); break;
        case SYSTEM_HAS_GPU_USAGE: value = snapshot->deviceGpuUtilisationPercent.IsAvailable(); break;
        case SYSTEM_HAS_GPU_MEMORY_USAGE: value = snapshot->vramUtilisationPercent.IsAvailable(); break;
        case SYSTEM_HAS_GPU_MEMORY_USED: value = snapshot->vramUsedBytes.IsAvailable(); break;
        case SYSTEM_HAS_GPU_MEMORY_TOTAL: value = snapshot->vramTotalBytes.IsAvailable(); break;
        case SYSTEM_HAS_GPU_POWER: value = snapshot->powerWatts.IsAvailable(); break;
        case SYSTEM_HAS_GPU_CLOCK: value = snapshot->graphicsClockHertz.IsAvailable(); break;
        case SYSTEM_HAS_GPU_MEMORY_CLOCK: value = snapshot->memoryClockHertz.IsAvailable(); break;
        case SYSTEM_HAS_KODI_GPU_GRAPHICS_USAGE:
          value = snapshot->kodiGraphicsUtilisationPercent.IsAvailable();
          break;
        case SYSTEM_HAS_KODI_GPU_VIDEO_USAGE:
          value = snapshot->kodiVideoEngineUtilisationPercent.IsAvailable();
          break;
        default: value = false; break;
      }
      return true;
    }
    case SYSTEM_ETHERNET_LINK_ACTIVE:
      //! @todo seems this was never implemented!
      value = true;
      return true;
    case SYSTEM_MEDIA_DVD:
      value = CServiceBroker::GetMediaManager().IsDiscInDrive();
      return true;
    case SYSTEM_MEDIA_AUDIO_CD:
#ifdef HAS_OPTICAL_DRIVE
      if (CServiceBroker::GetMediaManager().IsDiscInDrive())
      {
        const std::shared_ptr<MEDIA_DETECT::CCdInfo> pCdInfo{
            CServiceBroker::GetMediaManager().GetCdInfo("", true)};
        value =
            pCdInfo && (pCdInfo->IsAudio(1) || pCdInfo->IsCDExtra(1) || pCdInfo->IsMixedMode(1));
      }
      else
#endif
      {
        value = false;
      }
      return true;
#ifdef HAS_OPTICAL_DRIVE
    case SYSTEM_DVDREADY:
      value = CServiceBroker::GetMediaManager().GetDriveStatus() != DriveState::NOT_READY;
      return true;
    case SYSTEM_TRAYOPEN:
      value = CServiceBroker::GetMediaManager().GetDriveStatus() == DriveState::OPEN;
      return true;
#endif
    case SYSTEM_MEDIA_BLURAY_PLAYLIST:
#if defined(HAS_OPTICAL_DRIVE) && defined(HAVE_LIBBLURAY)
      if (CServiceBroker::GetMediaManager().IsDiscInDrive())
      {
        value = CServiceBroker::GetMediaManager().HasMediaBlurayPlaylist();
      }
      else
#endif
      {
        value = false;
      }
      return true;
    case SYSTEM_CAN_POWERDOWN:
      value = CServiceBroker::GetPowerManager().CanPowerdown();
      return true;
    case SYSTEM_CAN_SUSPEND:
      value = CServiceBroker::GetPowerManager().CanSuspend();
      return true;
    case SYSTEM_CAN_HIBERNATE:
      value = CServiceBroker::GetPowerManager().CanHibernate();
      return true;
    case SYSTEM_CAN_REBOOT:
      value = CServiceBroker::GetPowerManager().CanReboot();
      return true;
    case SYSTEM_SCREENSAVER_ACTIVE:
    case SYSTEM_IS_SCREENSAVER_INHIBITED:
    case SYSTEM_DPMS_ACTIVE:
    case SYSTEM_IDLE_SHUTDOWN_INHIBITED:
    case SYSTEM_IDLE_TIME:
    {
      auto& components = CServiceBroker::GetAppComponents();
      const auto appPower = components.GetComponent<CApplicationPowerHandling>();
      switch (info.GetInfo())
      {
        case SYSTEM_SCREENSAVER_ACTIVE:
          value = appPower->IsInScreenSaver();
          return true;
        case SYSTEM_IS_SCREENSAVER_INHIBITED:
          value = appPower->IsScreenSaverInhibited();
          return true;
        case SYSTEM_DPMS_ACTIVE:
          value = appPower->IsDPMSActive();
          return true;
        case SYSTEM_IDLE_SHUTDOWN_INHIBITED:
          value = appPower->IsIdleShutdownInhibited();
          return true;
        case SYSTEM_IDLE_TIME:
          GUIProcessingObservationScope::ObserveNextWallClockSecond();
          value = appPower->GlobalIdleTime() >= static_cast<int>(info.GetData1());
          return true;
        default:
          return false;
      }
    }
    case SYSTEM_HASLOCKS:
      value = CServiceBroker::GetSettingsComponent()
                  ->GetProfileManager()
                  ->GetMasterProfile()
                  .getLockMode() != LockMode::EVERYONE;
      return true;
    case SYSTEM_HAS_PVR:
      value = true;
      return true;
    case SYSTEM_HAS_PVR_ADDON:
      value = CServiceBroker::GetAddonMgr().HasAddons(ADDON::AddonType::PVRDLL);
      return true;
    case SYSTEM_HAS_CMS:
#if defined(HAS_GL) || defined(HAS_DX)
      value = true;
#else
      value = false;
#endif
      return true;
    case SYSTEM_ISMASTER:
      value = CServiceBroker::GetSettingsComponent()
                      ->GetProfileManager()
                      ->GetMasterProfile()
                      .getLockMode() != LockMode::EVERYONE &&
              g_passwordManager.bMasterUser;
      return true;
    case SYSTEM_IS_HDR_GUI_COMPOSITE:
    {
      const auto winSystem = CServiceBroker::GetWinSystem();
      value = winSystem && winSystem->IsHdrComposite();
      return true;
    }
    case SYSTEM_ISFULLSCREEN:
      value = CServiceBroker::GetWinSystem()->IsFullScreen();
      return true;
    case SYSTEM_ISSTANDALONE:
      value = CServiceBroker::GetAppParams()->IsStandAlone();
      return true;
    case SYSTEM_HAS_SHUTDOWN:
      value = (CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(
                   CSettings::SETTING_POWERMANAGEMENT_SHUTDOWNTIME) > 0);
      return true;
    case SYSTEM_LOGGEDON:
      value =
          !(CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_LOGIN_SCREEN);
      return true;
    case SYSTEM_SHOW_EXIT_BUTTON:
      value = CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_showExitButton;
      return true;
    case SYSTEM_HAS_LOGINSCREEN:
      value = CServiceBroker::GetSettingsComponent()->GetProfileManager()->UsingLoginScreen();
      return true;
    case SYSTEM_INTERNET_STATE:
      value = g_sysinfo.HasInternet();
      return true;
    case SYSTEM_HAS_CORE_ID:
      value = CServiceBroker::GetCPUInfo()->HasCoreId(info.GetData1());
      return true;
    case SYSTEM_DATE:
    {
      if (info.GetData2() == -1) // info doesn't contain valid startDate
        return false;
      const CDateTime date = CDateTime::GetCurrentDateTime();
      int currentDate = date.GetMonth() * 100 + date.GetDay();
      int startDate = info.GetData1();
      int stopDate = info.GetData2();

      if (stopDate < startDate)
        value = currentDate >= startDate || currentDate < stopDate;
      else
        value = currentDate >= startDate && currentDate < stopDate;
      return true;
    }
    case SYSTEM_TIME:
    {
      GUIProcessingObservationScope::ObserveNextWallClockMinute();
      int currentTime = CDateTime::GetCurrentDateTime().GetMinuteOfDay();
      int startTime = info.GetData1();
      int stopTime = info.GetData2();

      if (stopTime < startTime)
        value = currentTime >= startTime || currentTime < stopTime;
      else
        value = currentTime >= startTime && currentTime < stopTime;
      return true;
    }
    case SYSTEM_ALARM_LESS_OR_EQUAL:
    {
      int time = std::lrint(g_alarmClock.GetRemaining(info.GetData3()));
      int timeCompare = info.GetData2();
      if (time > 0)
        value = timeCompare >= time;
      else
        value = false;
      return true;
    }
    case SYSTEM_HAS_ALARM:
      value = g_alarmClock.HasAlarm(info.GetData3());
      return true;
    case SYSTEM_SUPPORTS_CPU_USAGE:
      value = CServiceBroker::GetCPUInfo()->SupportsCPUUsage();
      return true;
    case SYSTEM_GET_BOOL:
      if (info.GetData3() == "gamesgeneral.enable")
      {
        const auto setting =
            CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(info.GetData3());
        if (!setting || typeid(*setting) != typeid(CSettingBool) ||
            setting->GetId() != info.GetData3() || setting->IsReference())
          GUIProcessingObservationScope::ObserveUnnotifiedInformation();
        value = setting && setting->GetType() == SettingType::Boolean &&
                static_cast<const CSettingBool&>(*setting).GetValue();
      }
      else
        value = CServiceBroker::GetSettingsComponent()->GetSettings()->GetBool(info.GetData3());
      return true;
    case SYSTEM_SETTING:
    {
      if (StringUtils::EqualsNoCase(info.GetData3(), "hidewatched"))
      {
        const CGUIMediaWindow* window{GUIINFO::GetMediaWindow(contextWindow)};
        if (window)
        {
          value = CMediaSettings::GetInstance().GetWatchedMode(
                      window->CurrentDirectory().GetContent()) == WatchedMode::UNWATCHED;
          return true;
        }
      }
      else if (StringUtils::EqualsNoCase(info.GetData3(), "hideunwatchedepisodethumbs"))
      {
        const std::shared_ptr<CSettingList> setting(std::dynamic_pointer_cast<CSettingList>(
            CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
                CSettings::SETTING_VIDEOLIBRARY_SHOWUNWATCHEDPLOTS)));
        value = setting && !CSettingUtils::FindIntInList(
                               setting, CSettings::VIDEOLIBRARY_THUMB_SHOW_UNWATCHED_EPISODE);
        return true;
      }
      break;
    }
    default:
      break;
  }

  return false;
}
