/*
 *  Copyright (C) 2012-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "guilib/guiinfo/PlayerGUIInfo.h"

#include "FileItem.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "URL.h"
#include "Util.h"
#include "application/Application.h"
#include "application/AppInboundProtocol.h"
#include "guilib/GUIProcessingObservation.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationVolumeHandling.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "cores/DataCacheCore.h"
#include "cores/EdlEdit.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIDialog.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/guiinfo/GUIInfo.h"
#include "guilib/guiinfo/GUIInfoHelper.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"

#include <charconv>
#include <chrono>
#include <cmath>
#include <memory>

using namespace KODI::GUILIB::GUIINFO;

namespace
{
const char* RouteName(RendererRealizationRouteKind route)
{
  switch (route)
  {
    case RendererRealizationRouteKind::HOST_PLANES:
      return "host-planes";
    case RendererRealizationRouteKind::EXTERNAL_RESOURCE:
      return "external-resource";
    case RendererRealizationRouteKind::NONE:
    default:
      return "none";
  }
}

const char* TargetName(std::optional<KODI::VIDEO::VideoRenderTargetFormat> target)
{
  if (!target)
    return "none";

  switch (*target)
  {
    case KODI::VIDEO::VideoRenderTargetFormat::RGBA8:
      return "rgba8";
    case KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT:
      return "rgba16-float";
    case KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER:
      return "rgba16-float-or-better";
    default:
      return "unknown";
  }
}

const char* OutputModeName(KODI::VIDEO::VideoOutputMode mode)
{
  switch (mode)
  {
    case KODI::VIDEO::VideoOutputMode::SDR:
      return "sdr";
    case KODI::VIDEO::VideoOutputMode::HDR_PQ:
      return "hdr-pq";
    case KODI::VIDEO::VideoOutputMode::HDR_HLG:
      return "hdr-hlg";
    case KODI::VIDEO::VideoOutputMode::NATIVE_DOLBY_VISION:
      return "dolby-vision";
    case KODI::VIDEO::VideoOutputMode::INVALID:
    default:
      return "invalid";
  }
}

const char* ResourceRoleName(RendererRealizationResourceRole role)
{
  switch (role)
  {
    case RendererRealizationResourceRole::PRIMARY:
      return "primary";
    case RendererRealizationResourceRole::AUXILIARY:
      return "auxiliary";
    case RendererRealizationResourceRole::NONE:
    default:
      return "none";
  }
}

const char* TargetLifecycleName(KODI::VIDEO::PresentationTargetLifecycle lifecycle)
{
  switch (lifecycle)
  {
    case KODI::VIDEO::PresentationTargetLifecycle::PREPARING:
      return "preparing";
    case KODI::VIDEO::PresentationTargetLifecycle::ACTIVE:
      return "active";
    case KODI::VIDEO::PresentationTargetLifecycle::RETIRING:
      return "retiring";
    case KODI::VIDEO::PresentationTargetLifecycle::TERMINAL:
      return "terminal";
  }
  return "unknown";
}

const char* TargetAdmissionName(KODI::VIDEO::PresentationTargetUseAdmission admission)
{
  return admission == KODI::VIDEO::PresentationTargetUseAdmission::OPEN ? "open" : "closed";
}

const char* GuiStateName(KODI::VIDEO::GuiCompositeParticipantState state)
{
  switch (state)
  {
    case KODI::VIDEO::GuiCompositeParticipantState::PREPARING:
      return "preparing";
    case KODI::VIDEO::GuiCompositeParticipantState::READY:
      return "ready";
    case KODI::VIDEO::GuiCompositeParticipantState::PROMOTION_QUALIFIED:
      return "promotion-qualified";
    case KODI::VIDEO::GuiCompositeParticipantState::ACTIVE:
      return "active";
    case KODI::VIDEO::GuiCompositeParticipantState::RETIRING:
      return "retiring";
    case KODI::VIDEO::GuiCompositeParticipantState::ABSENT:
      return "absent";
  }
  return "unknown";
}

const char* CodedFactOriginName(KODI::VIDEO::VideoSourceFactOrigin origin)
{
  using KODI::VIDEO::VideoSourceFactOrigin;
  switch (origin)
  {
    case VideoSourceFactOrigin::UNRESOLVED:
      return "unresolved";
    case VideoSourceFactOrigin::FRAME:
      return "frame";
    case VideoSourceFactOrigin::CODEC:
      return "codec";
    case VideoSourceFactOrigin::STREAM:
      return "stream";
    case VideoSourceFactOrigin::DEMUXER:
      return "demuxer";
    case VideoSourceFactOrigin::PRODUCER:
      return "producer";
    case VideoSourceFactOrigin::INFERRED_STRUCTURE:
      return "inferred-structure";
    case VideoSourceFactOrigin::INFERRED_CADENCE:
      return "inferred-cadence";
    case VideoSourceFactOrigin::DEFAULTED:
      return "defaulted";
  }
  return "unresolved";
}

std::string CodedFactValue(const KODI::VIDEO::VideoSourceCodedFact& fact)
{
  using KODI::VIDEO::VideoSourceFactAvailability;
  switch (fact.availability)
  {
    case VideoSourceFactAvailability::KNOWN:
      return fact.value;
    case VideoSourceFactAvailability::KNOWN_ABSENT:
      return "absent";
    case VideoSourceFactAvailability::NOT_OBSERVED:
      return "not-observed";
    case VideoSourceFactAvailability::UNRESOLVED:
      return "unresolved";
  }
  return "unresolved";
}

std::string CodedFactVerbose(const KODI::VIDEO::VideoSourceCodedFact& fact)
{
  const auto value = CodedFactValue(fact);
  if (fact.origin == KODI::VIDEO::VideoSourceFactOrigin::UNRESOLVED)
    return value;

  return StringUtils::Format("{}@{}", value, CodedFactOriginName(fact.origin));
}

std::string FormatCodedSourceCompact(const KODI::VIDEO::VideoSourceCodedFormat& coded)
{
  return StringUtils::Format("codec={} profile={} level={} container={}",
                             CodedFactValue(coded.codec), CodedFactValue(coded.profile),
                             CodedFactValue(coded.level), CodedFactValue(coded.container));
}

std::string FormatCodedSourceVerbose(const KODI::VIDEO::VideoSourceCodedFormat& coded)
{
  return StringUtils::Format("coded={{codec={} profile={} level={} container={}}}",
                             CodedFactVerbose(coded.codec), CodedFactVerbose(coded.profile),
                             CodedFactVerbose(coded.level), CodedFactVerbose(coded.container));
}
} // unnamed namespace

CPlayerGUIInfo::CPlayerGUIInfo()
  : m_appPlayer(CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>()),
    m_appVolume(CServiceBroker::GetAppComponents().GetComponent<CApplicationVolumeHandling>())
{
}

CPlayerGUIInfo::~CPlayerGUIInfo() = default;

int CPlayerGUIInfo::GetTotalPlayTime() const
{
  return std::lrint(g_application.GetTotalTime());
}

int CPlayerGUIInfo::GetPlayTime() const
{
  return std::lrint(g_application.GetTime());
}

int CPlayerGUIInfo::GetPlayTimeRemaining() const
{
  int iReverse = GetTotalPlayTime() - std::lrint(g_application.GetTime());
  return iReverse > 0 ? iReverse : 0;
}

float CPlayerGUIInfo::GetSeekPercent(bool* notificationQualified) const
{
  bool durationQualified = false;
  bool timeQualified = false;
  const double total = g_application.GetTotalTime(notificationQualified ? &durationQualified : nullptr);
  const double current = g_application.GetTime(notificationQualified ? &timeQualified : nullptr);
  if (notificationQualified)
    *notificationQualified = durationQualified && timeQualified;

  const int iTotal = std::lrint(total);
  if (iTotal == 0)
    return 0.0f;

  float fPercentPlayTime = static_cast<float>(current * 1000) / iTotal * 0.1f;
  float fPercentPerSecond = 100.0f / static_cast<float>(iTotal);
  float fPercent =
      fPercentPlayTime + fPercentPerSecond * m_appPlayer->GetSeekHandler().GetSeekSize();
  fPercent = std::max(0.0f, std::min(fPercent, 100.0f));
  return fPercent;
}

std::string CPlayerGUIInfo::GetCurrentPlayTime(TIME_FORMAT format, bool* notificationQualified) const
{
  bool durationQualified = false;
  bool timeQualified = false;
  const double total = g_application.GetTotalTime(notificationQualified ? &durationQualified : nullptr);
  const double current = g_application.GetTime(notificationQualified ? &timeQualified : nullptr);
  if (notificationQualified)
    *notificationQualified = durationQualified && timeQualified;

  if (format == TIME_FORMAT_GUESS && std::lrint(total) >= 3600)
    format = TIME_FORMAT_HH_MM_SS;

  return StringUtils::SecondsToTimeString(std::lrint(current), format);
}

std::string CPlayerGUIInfo::GetCurrentPlayTimeRemaining(TIME_FORMAT format,
                                                       bool* notificationQualified) const
{
  bool durationQualified = false;
  bool timeQualified = false;
  const double total = g_application.GetTotalTime(notificationQualified ? &durationQualified : nullptr);
  const double current = g_application.GetTime(notificationQualified ? &timeQualified : nullptr);
  if (notificationQualified)
    *notificationQualified = durationQualified && timeQualified;

  if (format == TIME_FORMAT_GUESS && std::lrint(total) >= 3600)
    format = TIME_FORMAT_HH_MM_SS;

  int iTimeRemaining = std::lrint(total - current);
  if (iTimeRemaining)
    return StringUtils::SecondsToTimeString(iTimeRemaining, format);

  return std::string();
}

std::string CPlayerGUIInfo::GetDuration(TIME_FORMAT format) const
{
  bool qualified = false;
  const int iTotal = std::lrint(g_application.GetTotalTime(&qualified));
  if (!qualified)
    GUIProcessingObservationScope::ObserveUnnotifiedInformation();
  if (iTotal > 0)
  {
    if (format == TIME_FORMAT_GUESS && iTotal >= 3600)
      format = TIME_FORMAT_HH_MM_SS;
    return StringUtils::SecondsToTimeString(iTotal, format);
  }
  return std::string();
}

std::string CPlayerGUIInfo::GetCurrentSeekTime(TIME_FORMAT format) const
{
  if (format == TIME_FORMAT_GUESS && GetTotalPlayTime() >= 3600)
    format = TIME_FORMAT_HH_MM_SS;

  return StringUtils::SecondsToTimeString(
      g_application.GetTime() + m_appPlayer->GetSeekHandler().GetSeekSize(), format);
}

std::string CPlayerGUIInfo::GetSeekTime(TIME_FORMAT format) const
{
  std::optional<std::chrono::steady_clock::time_point> deadline;
  const auto code = m_appPlayer->GetSeekHandler().GetGuiTimeCodeSeconds(deadline);
  if (!code)
    return {};
  if (deadline)
    GUIProcessingObservationScope::ObserveDeadline(*deadline);
  else
    GUIProcessingObservationScope::ObserveUnnotifiedInformation();
  const int iSeekTimeCode = *code;
  if (format == TIME_FORMAT_GUESS && iSeekTimeCode >= 3600)
    format = TIME_FORMAT_HH_MM_SS;

  return StringUtils::SecondsToTimeString(iSeekTimeCode, format);
}

void CPlayerGUIInfo::SetShowTime(bool showtime)
{
  if (m_playerShowTime.exchange(showtime) != showtime)
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}

void CPlayerGUIInfo::SetShowInfo(bool showinfo)
{
  if (m_playerShowInfo.exchange(showinfo) != showinfo)
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
    m_events.Publish(PlayerShowInfoChangedEvent(m_playerShowInfo));
  }
}

bool CPlayerGUIInfo::ToggleShowInfo()
{
  SetShowInfo(!m_playerShowInfo);
  return m_playerShowInfo;
}

bool CPlayerGUIInfo::InitCurrentItem(CFileItem* item)
{
  if (item && m_appPlayer->IsPlaying())
  {
    CLog::Log(LOGDEBUG, "CPlayerGUIInfo::InitCurrentItem({})", CURL::GetRedacted(item->GetPath()));
    m_currentItem = std::make_unique<CFileItem>(*item);
  }
  else
  {
    m_currentItem.reset();
  }
  return false;
}

bool CPlayerGUIInfo::GetLabel(std::string& value,
                              const CFileItem* item,
                              int contextWindow,
                              const CGUIInfo& info,
                              std::string* fallback) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // PLAYER_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case PLAYER_SEEKOFFSET:
    {
      int lastSeekOffset = CServiceBroker::GetDataCacheCore().GetSeekOffSet();
      std::string seekOffset = StringUtils::SecondsToTimeString(
          std::abs(lastSeekOffset / 1000), static_cast<TIME_FORMAT>(info.GetData1()));
      if (lastSeekOffset < 0)
        value = "-" + seekOffset;
      else if (lastSeekOffset > 0)
        value = "+" + seekOffset;
      return true;
    }
    case PLAYER_PROGRESS:
    {
      bool qualified = false;
      value = std::to_string(std::lrintf(g_application.GetPercentage(
          GUIProcessingObservationScope::IsInformationCandidate() ? &qualified : nullptr)));
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_PROGRESS_CACHE:
    {
      bool qualified = false;
      value = std::to_string(std::lrintf(g_application.GetCachePercentage(
          GUIProcessingObservationScope::IsInformationCandidate() ? &qualified : nullptr)));
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_VOLUME:
      value =
          StringUtils::Format("{:2.1f} dB", CAEUtil::PercentToGain(m_appVolume->GetVolumeRatio()));
      return true;
    case PLAYER_SUBTITLE_DELAY:
      value = StringUtils::Format("{:2.3f} s", m_appPlayer->GetVideoSettings().m_SubtitleDelay);
      return true;
    case PLAYER_AUDIO_DELAY:
      value = StringUtils::Format("{:2.3f} s", m_appPlayer->GetVideoSettings().m_AudioDelay);
      return true;
    case PLAYER_CHAPTER:
    {
      bool qualified = false;
      value = StringUtils::Format("{:02}", m_appPlayer->GetChapter(&qualified));
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_CHAPTERCOUNT:
    {
      bool qualified = false;
      value = StringUtils::Format("{:02}", m_appPlayer->GetChapterCount(&qualified));
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_CHAPTERNAME:
    {
      bool qualified = false;
      m_appPlayer->GetChapterName(value, -1, &qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_PATH:
    case PLAYER_FILENAME:
    case PLAYER_FILEPATH:
      value = GUIINFO::GetFileInfoLabelValueFromPath(info.GetInfo(), item->GetPath());
      return true;
    case PLAYER_TITLE:
      // use label or drop down to title from path
      value = item->GetLabel();
      if (value.empty())
        value = CUtil::GetTitleFromPath(item->GetPath());
      return true;
    case PLAYER_PLAYSPEED:
    {
      float speed = m_appPlayer->GetPlaySpeed();
      if (speed == 1.0f)
        speed = m_appPlayer->GetPlayTempo();
      value = StringUtils::Format("{:.2f}", speed);
      return true;
    }
    case PLAYER_TIME:
    {
      bool timeQualified = false;
      bool durationQualified = true;
      const bool observe = GUIProcessingObservationScope::IsInformationCandidate();
      auto format = static_cast<TIME_FORMAT>(info.GetData1());
      if (format == TIME_FORMAT_GUESS &&
          std::lrint(g_application.GetTotalTime(observe ? &durationQualified : nullptr)) >= 3600)
        format = TIME_FORMAT_HH_MM_SS;
      value = StringUtils::SecondsToTimeString(
          std::lrint(g_application.GetTime(observe ? &timeQualified : nullptr)), format);
      if (!timeQualified || !durationQualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_START_TIME:
    {
      const CDateTime time(m_appPlayer->GetStartTime());
      value = time.GetAsLocalizedTime(static_cast<TIME_FORMAT>(info.GetData1()));
      return true;
    }
    case PLAYER_DURATION:
      value = GetDuration(static_cast<TIME_FORMAT>(info.GetData1()));
      return true;
    case PLAYER_TIME_REMAINING:
    {
      bool qualified = false;
      value = GetCurrentPlayTimeRemaining(static_cast<TIME_FORMAT>(info.GetData1()),
                                          GUIProcessingObservationScope::IsInformationCandidate()
                                              ? &qualified
                                              : nullptr);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_FINISH_TIME:
    {
      const bool observe = GUIProcessingObservationScope::IsInformationCandidate();
      bool timeQualified = false;
      bool durationQualified = false;
      GUIProcessingObservationScope::ObserveNextWallClockSecond();
      CDateTime time(CDateTime::GetCurrentDateTime());
      const int duration = std::lrint(g_application.GetTotalTime(observe ? &durationQualified : nullptr));
      const int position = std::lrint(g_application.GetTime(observe ? &timeQualified : nullptr));
      int playTimeRemaining = std::max(0, duration - position);
      if (!timeQualified || !durationQualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      float speed = m_appPlayer->GetPlaySpeed();
      float tempo = m_appPlayer->GetPlayTempo();
      if (speed == 1.0f)
        playTimeRemaining /= tempo;
      time += CDateTimeSpan(0, 0, 0, playTimeRemaining);
      value = time.GetAsLocalizedTime(static_cast<TIME_FORMAT>(info.GetData1()));
      return true;
    }
    case PLAYER_TIME_SPEED:
    {
      float speed = m_appPlayer->GetPlaySpeed();
      bool qualified = false;
      if (speed != 1.0f)
        value = StringUtils::Format("{} ({}x)",
                                    GetCurrentPlayTime(static_cast<TIME_FORMAT>(info.GetData1()),
                                                       GUIProcessingObservationScope::IsInformationCandidate()
                                                           ? &qualified
                                                           : nullptr),
                                    static_cast<int>(speed));
      else
        value = GetCurrentPlayTime(TIME_FORMAT_GUESS,
                                   GUIProcessingObservationScope::IsInformationCandidate()
                                       ? &qualified
                                       : nullptr);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_SEEKTIME:
      value = GetCurrentSeekTime(static_cast<TIME_FORMAT>(info.GetData1()));
      return true;
    case PLAYER_SEEKSTEPSIZE:
    {
      int seekSize = m_appPlayer->GetSeekHandler().GetSeekSize();
      std::string strSeekSize = StringUtils::SecondsToTimeString(
          abs(seekSize), static_cast<TIME_FORMAT>(info.GetData1()));
      if (seekSize < 0)
        value = "-" + strSeekSize;
      if (seekSize > 0)
        value = "+" + strSeekSize;
      return true;
    }
    case PLAYER_SEEKSTEPVALUE:
    {
      const int seekStepValue = m_appPlayer->GetSeekHandler().GetSeekStepValue();
      const std::string strSeekStepValue = StringUtils::SecondsToTimeString(
          abs(seekStepValue), static_cast<TIME_FORMAT>(info.GetData1()));
      if (seekStepValue < 0)
        value = "-" + strSeekStepValue;
      if (seekStepValue > 0)
        value = "+" + strSeekStepValue;
      return true;
    }
    case PLAYER_SEEKNUMERIC:
      value = GetSeekTime(static_cast<TIME_FORMAT>(info.GetData1()));
      return !value.empty();
    case PLAYER_CACHELEVEL:
    {
      bool qualified = false;
      int iLevel = m_appPlayer->GetCacheLevel(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      if (iLevel >= 0)
      {
        value = std::to_string(iLevel);
        return true;
      }
      break;
    }
    case PLAYER_ITEM_ART:
      value = item->GetArt(info.GetData3());
      return true;
    case PLAYER_ICON:
      value = item->GetArt("thumb");
      if (value.empty())
        value = item->GetArt("icon");
      if (fallback)
        *fallback = item->GetArt("icon");
      return true;
    case PLAYER_EDITLIST:
    case PLAYER_CUTS:
    case PLAYER_SCENE_MARKERS:
    case PLAYER_CHAPTERS:
    case PLAYER_BOOKMARKS:
      value = GetContentRanges(info.GetInfo());
      return true;

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // PLAYER_PROCESS_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case PLAYER_PROCESS_VIDEODECODER:
      value = CServiceBroker::GetDataCacheCore().GetVideoDecoderName();
      return true;
    case PLAYER_PROCESS_DEINTMETHOD:
      value = CServiceBroker::GetDataCacheCore().GetVideoDeintMethod();
      return true;
    case PLAYER_PROCESS_PIXELFORMAT:
      value = CServiceBroker::GetDataCacheCore().GetVideoPixelFormat();
      return true;
    case PLAYER_PROCESS_VIDEOFPS:
      value = StringUtils::Format("{:.3f}", CServiceBroker::GetDataCacheCore().GetVideoFps());
      return true;
    case PLAYER_PROCESS_VIDEODAR:
      value = StringUtils::Format("{:.2f}", CServiceBroker::GetDataCacheCore().GetVideoDAR());
      return true;
    case PLAYER_PROCESS_VIDEOWIDTH:
      value = StringUtils::FormatNumber(CServiceBroker::GetDataCacheCore().GetVideoWidth());
      return true;
    case PLAYER_PROCESS_VIDEOHEIGHT:
      value = StringUtils::FormatNumber(CServiceBroker::GetDataCacheCore().GetVideoHeight());
      return true;
    case PLAYER_PROCESS_VIDEOSCANTYPE:
      value = CServiceBroker::GetDataCacheCore().IsVideoInterlaced() ? "i" : "p";
      return true;
    case PLAYER_PROCESS_AUDIODECODER:
      value = CServiceBroker::GetDataCacheCore().GetAudioDecoderName();
      return true;
    case PLAYER_PROCESS_AUDIOCHANNELS:
      value = CServiceBroker::GetDataCacheCore().GetAudioChannels();
      return true;
    case PLAYER_PROCESS_AUDIOSAMPLERATE:
      value = StringUtils::FormatNumber(CServiceBroker::GetDataCacheCore().GetAudioSampleRate());
      return true;
    case PLAYER_PROCESS_AUDIOBITSPERSAMPLE:
      value = StringUtils::FormatNumber(CServiceBroker::GetDataCacheCore().GetAudioBitsPerSample());
      return true;
    case PLAYER_PROCESS_SUBTITLEDECODER:
      value = CServiceBroker::GetDataCacheCore().GetSubtitleDecoderName();
      return true;
    case PLAYER_PROCESS_AUDIO_LIVE_BITRATE:
      value = StringUtils::FormatNumber(CServiceBroker::GetDataCacheCore().GetAudioLiveBitRate() /
                                        1024);
      value += " " + CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(25019);
      return true;
    case PLAYER_PROCESS_AUDIO_QUEUE_LEVEL:
      value = std::to_string(CServiceBroker::GetDataCacheCore().GetAudioQueueLevel());
      return true;
    case PLAYER_PROCESS_AUDIO_QUEUE_DATA_LEVEL:
      value = std::to_string(CServiceBroker::GetDataCacheCore().GetAudioQueueDataLevel());
      return true;
    case PLAYER_PROCESS_VIDEO_LIVE_BITRATE:
      value = StringUtils::Format(
          "{:.1f}", CServiceBroker::GetDataCacheCore().GetVideoLiveBitRate() / 1048576.0);
      value += " " + CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(25020);
      return true;
    case PLAYER_PROCESS_VIDEO_QUEUE_LEVEL:
      value = std::to_string(CServiceBroker::GetDataCacheCore().GetVideoQueueLevel());
      return true;
    case PLAYER_PROCESS_VIDEO_QUEUE_DATA_LEVEL:
      value = std::to_string(CServiceBroker::GetDataCacheCore().GetVideoQueueDataLevel());
      return true;
    case PLAYER_PROCESS_PRESENTATION_SOURCE:
    case PLAYER_PROCESS_PRESENTATION_CODED:
    case PLAYER_PROCESS_PRESENTATION_PROCESSING:
    case PLAYER_PROCESS_PRESENTATION_QUALIFIED:
    case PLAYER_PROCESS_PRESENTATION_REALIZED:
    case PLAYER_PROCESS_PRESENTATION_SOURCE_COLOUR:
    case PLAYER_PROCESS_PRESENTATION_FRAME:
    case PLAYER_PROCESS_PRESENTATION_TARGET:
    case PLAYER_PROCESS_PRESENTATION_BACKEND:
    case PLAYER_PROCESS_PRESENTATION_GUI:
    case PLAYER_PROCESS_PRESENTATION_PREPARED:
    case PLAYER_PROCESS_PRESENTATION_PRESENTED:
    {
      const auto presentation = m_appPlayer->GetVideoPresentationInfo();
      if (!presentation.IsCurrent())
        return true;

      if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_SOURCE)
      {
        value = StringUtils::Format(
            "id={}:{}:{} handle={}:{} image={}x{} layout={} depth={}:{}:{} hdr={}",
            presentation.identity.epoch, presentation.identity.sequence,
            presentation.identity.timelineGeneration, presentation.handle.index,
            presentation.handle.generation, presentation.source.color.layout.decodedWidth,
            presentation.source.color.layout.decodedHeight,
            KODI::VIDEO::ToString(presentation.source.color.layout.kind),
            static_cast<unsigned int>(presentation.source.color.layout.sampleDepth),
            static_cast<unsigned int>(presentation.source.color.layout.storageDepth),
            static_cast<unsigned int>(presentation.source.color.layout.packing.bitShift),
            KODI::VIDEO::ToString(presentation.source.color.classification));
        value += " " + FormatCodedSourceVerbose(presentation.source.coded);
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_CODED)
      {
        value = FormatCodedSourceCompact(presentation.source.coded);
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_SOURCE_COLOUR)
      {
        value = StringUtils::Format("classification={} range={} transfer={} primaries={} matrix={} scale={}",
                                    KODI::VIDEO::ToString(presentation.source.color.classification),
                                    KODI::VIDEO::ToString(presentation.source.color.encoding.range),
                                    static_cast<int>(presentation.source.color.encoding.transfer),
                                    static_cast<int>(presentation.source.color.encoding.primaries),
                                    static_cast<int>(presentation.source.color.encoding.matrix),
                                    static_cast<int>(presentation.scale.relationship));
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_PROCESSING)
      {
        if (!presentation.rendererExecution)
          return true;
        const auto& result = *presentation.rendererExecution;
        value = StringUtils::Format("exec={} route={} role={} target={} imported={} draw={}",
                                    result.rendererExecutionGeneration,
                                    RouteName(result.routeKind), ResourceRoleName(result.resourceRole),
                                    TargetName(result.processingTarget),
                                    result.importedRepresentation ? "yes" : "no",
                                    result.HasPresentationDraw() ? "yes" : "no");
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_FRAME)
      {
        value = StringUtils::Format("handle={} targetUse={}", presentation.handle.ToString(),
                                    presentation.targetUse ? "present" : "unknown");
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_TARGET)
      {
        if (!presentation.presentationTarget || !presentation.targetUse ||
            !presentation.presentationTarget->active ||
            presentation.presentationTarget->active->generation !=
                presentation.targetUse->targetGeneration)
          value = "target=uncorrelated";
        else
          value = StringUtils::Format(
              "generation={} lifecycle={} admission={} use=correlated",
              presentation.presentationTarget->active->generation.value,
              TargetLifecycleName(presentation.presentationTarget->active->lifecycle),
              TargetAdmissionName(presentation.presentationTarget->active->useAdmission));
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_BACKEND)
      {
        if (!presentation.targetRealization)
          value = "realization=unknown";
        else if (!presentation.targetRealization->realization)
          value = "realization=not-ready";
        else
          value = StringUtils::Format(
              "realization={} renderer={} target={}",
              static_cast<int>(presentation.targetRealization->realization->lifecycle),
              presentation.targetRealization->rendererExecutionGeneration,
              presentation.targetRealization->realization->binding.targetGeneration.value);
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_GUI)
      {
        if (!presentation.guiComposite)
          value = "gui=uncorrelated";
        else
          value = StringUtils::Format("state={} physical={} use={}",
                                      GuiStateName(presentation.guiComposite->state),
                                      presentation.guiComposite->activePhysicalResourceAvailable
                                          ? "available"
                                          : "unavailable",
                                      presentation.guiComposite->consumerUse ? "correlated"
                                                                             : "none");
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_PREPARED)
      {
        value = StringUtils::Format("surface={} gui={}", presentation.preparedSurface ? "current" : "uncorrelated",
                                    presentation.preparedGui ? "current" : "uncorrelated");
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_PRESENTED)
      {
        if (!presentation.presentedOutput)
          value = "presented=unknown";
        else
          value = StringUtils::Format(
              "presented={} handle={} renderer={} publication={} command=correlated",
              StringUtils::Format("{}:{}:{}", presentation.presentedOutput->identity.epoch,
                                  presentation.presentedOutput->identity.sequence,
                                  presentation.presentedOutput->identity.timelineGeneration),
              presentation.presentedOutput->handle.ToString(),
              presentation.presentedOutput->rendererExecutionGeneration,
              presentation.presentedOutput->publicationGeneration);
      }
      else if (info.GetInfo() == PLAYER_PROCESS_PRESENTATION_QUALIFIED)
      {
        if (!presentation.qualifiedOutput)
          return true;
        value = StringUtils::Format("mode={} mailbox={} qualification={} gens={}/{}/{} target={}",
                                    OutputModeName(presentation.qualifiedOutput->policy.desiredOutput.mode),
                                    presentation.qualifiedOutput->mailboxGeneration,
                                    presentation.qualifiedOutput->qualificationGeneration,
                                    presentation.qualifiedOutput->authorization.rendererGeneration,
                                    presentation.qualifiedOutput->authorization.displayGeneration,
                                    presentation.qualifiedOutput->authorization.settingsGeneration,
                                    presentation.targetUse ? "qualified" : "unknown");
      }
      else if (presentation.realizedOutput)
      {
        const auto& output = *presentation.realizedOutput;
        value = output.status == KODI::VIDEO::VideoRealizedOutputStatus::ACTIVE
                    ? StringUtils::Format("active lifetime={} binding={} image={} depth={} presented={}",
                                          output.outputLifetimeGeneration, output.bindingGeneration,
                                          output.imageDescriptionGeneration,
                                          output.channelDepth
                                              ? std::to_string(*output.channelDepth)
                                              : "unknown",
                                          presentation.presentedOutput ? "yes" : "no")
                    : "uncorrelated";
      }
      return true;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // PLAYLIST_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case PLAYLIST_LENGTH:
    case PLAYLIST_POSITION:
    case PLAYLIST_RANDOM:
    case PLAYLIST_REPEAT:
      value = GUIINFO::GetPlaylistLabel(info.GetInfo(),
                                        PLAYLIST::Id{static_cast<int>(info.GetData1())});
      return true;
    default:
      break;
  }

  return false;
}

bool CPlayerGUIInfo::GetInt(int& value,
                            const CGUIListItem* gitem,
                            int contextWindow,
                            const CGUIInfo& info) const
{
  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // PLAYER_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case PLAYER_VOLUME:
      value = static_cast<int>(m_appVolume->GetVolumePercent());
      return true;
    case PLAYER_PROGRESS:
    {
      bool qualified = false;
      value = std::lrintf(g_application.GetPercentage(
          GUIProcessingObservationScope::IsInformationCandidate() ? &qualified : nullptr));
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_PROGRESS_CACHE:
    {
      bool qualified = false;
      value = std::lrintf(g_application.GetCachePercentage(
          GUIProcessingObservationScope::IsInformationCandidate() ? &qualified : nullptr));
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_SEEKBAR:
    {
      bool qualified = false;
      value = std::lrintf(GetSeekPercent(
          GUIProcessingObservationScope::IsInformationCandidate() ? &qualified : nullptr));
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_CACHELEVEL:
    {
      bool qualified = false;
      value = m_appPlayer->GetCacheLevel(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_CHAPTER:
    {
      bool qualified = false;
      value = m_appPlayer->GetChapter(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_CHAPTERCOUNT:
    {
      bool qualified = false;
      value = m_appPlayer->GetChapterCount(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_SUBTITLE_DELAY:
      value = m_appPlayer->GetSubtitleDelay();
      return true;
    case PLAYER_AUDIO_DELAY:
      value = m_appPlayer->GetAudioDelay();
      return true;
    case PLAYER_PROCESS_AUDIO_QUEUE_LEVEL:
      value = CServiceBroker::GetDataCacheCore().GetAudioQueueLevel();
      return true;
    case PLAYER_PROCESS_AUDIO_QUEUE_DATA_LEVEL:
      value = CServiceBroker::GetDataCacheCore().GetAudioQueueDataLevel();
      return true;
    case PLAYER_PROCESS_VIDEO_QUEUE_LEVEL:
      value = CServiceBroker::GetDataCacheCore().GetVideoQueueLevel();
      return true;
    case PLAYER_PROCESS_VIDEO_QUEUE_DATA_LEVEL:
      value = CServiceBroker::GetDataCacheCore().GetVideoQueueDataLevel();
      return true;
    default:
      break;
  }

  return false;
}

bool CPlayerGUIInfo::GetBool(bool& value,
                             const CGUIListItem* gitem,
                             int contextWindow,
                             const CGUIInfo& info) const
{
  const CFileItem* item = nullptr;
  if (gitem->IsFileItem())
    item = static_cast<const CFileItem*>(gitem);

  switch (info.GetInfo())
  {
    ///////////////////////////////////////////////////////////////////////////////////////////////
    // PLAYER_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case PLAYER_SHOWINFO:
      value = m_playerShowInfo;
      return true;
    case PLAYER_SHOWTIME:
      value = m_playerShowTime;
      return true;
    case PLAYER_MUTED:
      value = (m_appVolume->IsMuted() ||
               m_appVolume->GetVolumeRatio() <= CApplicationVolumeHandling::VOLUME_MINIMUM);
      return true;
    case PLAYER_HAS_MEDIA:
    {
      bool qualified = false;
      value = m_appPlayer->IsPlaying(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_HAS_AUDIO:
    case PLAYER_HAS_VIDEO:
    {
      bool qualified = false;
      value = info.GetInfo() == PLAYER_HAS_AUDIO ? m_appPlayer->IsPlayingAudio(&qualified)
                                                : m_appPlayer->IsPlayingVideo(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_HAS_GAME:
    {
      bool qualified = false;
      value = m_appPlayer->IsPlayingGame(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_IS_REMOTE:
      value = m_appPlayer->IsRemotePlaying();
      return true;
    case PLAYER_IS_EXTERNAL:
      value = m_appPlayer->IsExternalPlaying();
      return true;
    case PLAYER_IS_LIVE:
    {
      bool qualified = false;
      value = m_appPlayer->IsLiveStream(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_PLAYING:
      value = m_appPlayer->GetPlaySpeed() == 1.0f;
      return true;
    case PLAYER_PAUSED:
    {
      bool qualified = false;
      value = m_appPlayer->IsPausedPlayback(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_REWINDING:
      value = m_appPlayer->GetPlaySpeed() < 0.0f;
      return true;
    case PLAYER_FORWARDING:
      value = m_appPlayer->GetPlaySpeed() > 1.5f;
      return true;
    case PLAYER_REWINDING_2x:
      value = m_appPlayer->GetPlaySpeed() == -2;
      return true;
    case PLAYER_REWINDING_4x:
      value = m_appPlayer->GetPlaySpeed() == -4;
      return true;
    case PLAYER_REWINDING_8x:
      value = m_appPlayer->GetPlaySpeed() == -8;
      return true;
    case PLAYER_REWINDING_16x:
      value = m_appPlayer->GetPlaySpeed() == -16;
      return true;
    case PLAYER_REWINDING_32x:
      value = m_appPlayer->GetPlaySpeed() == -32;
      return true;
    case PLAYER_FORWARDING_2x:
      value = m_appPlayer->GetPlaySpeed() == 2;
      return true;
    case PLAYER_FORWARDING_4x:
      value = m_appPlayer->GetPlaySpeed() == 4;
      return true;
    case PLAYER_FORWARDING_8x:
      value = m_appPlayer->GetPlaySpeed() == 8;
      return true;
    case PLAYER_FORWARDING_16x:
      value = m_appPlayer->GetPlaySpeed() == 16;
      return true;
    case PLAYER_FORWARDING_32x:
      value = m_appPlayer->GetPlaySpeed() == 32;
      return true;
    case PLAYER_CAN_PAUSE:
    {
      bool qualified = false;
      value = m_appPlayer->CanPause(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_CAN_SEEK:
    {
      bool qualified = false;
      value = m_appPlayer->CanSeek(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_SUPPORTS_TEMPO:
    {
      bool qualified = false;
      value = m_appPlayer->SupportsTempo(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_IS_TEMPO:
      value = (m_appPlayer->GetPlayTempo() != 1.0f && m_appPlayer->GetPlaySpeed() == 1.0f);
      return true;
    case PLAYER_CACHING:
    {
      bool qualified = false;
      value = m_appPlayer->IsCaching(&qualified);
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_SEEKBAR:
    {
      const CGUIDialog* seekBar{
          CServiceBroker::GetGUI()->GetWindowManager().GetDialog(WINDOW_DIALOG_SEEK_BAR)};
      value = seekBar ? seekBar->IsDialogRunning() : false;
      return true;
    }
    case PLAYER_SEEKING:
    {
      std::optional<std::chrono::steady_clock::time_point> deadline;
      value = m_appPlayer->GetSeekHandler().InProgress(&deadline);
      if (deadline)
        GUIProcessingObservationScope::ObserveDeadline(*deadline);
      return true;
    }
    case PLAYER_HASPERFORMEDSEEK:
    {
      int requestedLastSecondInterval{0};
      std::from_chars_result result =
          std::from_chars(info.GetData3().data(), info.GetData3().data() + info.GetData3().size(),
                          requestedLastSecondInterval);
      if (result.ec == std::errc::invalid_argument)
      {
        value = false;
        return false;
      }

      // Preserve legacy parsing results, but malformed parameters cannot certify sleep.
      if (result.ec != std::errc{} || result.ptr != info.GetData3().data() + info.GetData3().size())
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();

      const auto deadline = CServiceBroker::GetDataCacheCore().RecentSeekDeadline(
          requestedLastSecondInterval);
      value = deadline.has_value();
      if (deadline)
        GUIProcessingObservationScope::ObserveDeadline(*deadline);
      return true;
    }
    case PLAYER_PASSTHROUGH:
      value = m_appPlayer->IsPassthrough();
      return true;
    case PLAYER_ISINTERNETSTREAM:
      if (item)
      {
        value = URIUtils::IsInternetStream(item->GetDynPath());
        return true;
      }
      break;
    case PLAYER_HAS_PROGRAMS:
      value = (m_appPlayer->GetProgramsCount() > 1) ? true : false;
      return true;
    case PLAYER_HAS_RESOLUTIONS:
      value = CServiceBroker::GetWinSystem()->GetGfxContext().IsFullScreenRoot() &&
              CResolutionUtils::HasWhitelist();
      return true;
    case PLAYER_HASDURATION:
    {
      bool qualified = false;
      value = g_application.GetTotalTime(&qualified) > 0;
      if (!qualified)
        GUIProcessingObservationScope::ObserveUnnotifiedInformation();
      return true;
    }
    case PLAYER_FRAMEADVANCE:
      value = CServiceBroker::GetDataCacheCore().IsFrameAdvance();
      return true;
    case PLAYER_HAS_SCENE_MARKERS:
      value = !CServiceBroker::GetDataCacheCore().GetSceneMarkers().empty();
      return true;
    case PLAYER_HAS_BOOKMARKS:
      value = !CServiceBroker::GetDataCacheCore().GetBookmarks().empty();
      return true;

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // PLAYLIST_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case PLAYLIST_ISRANDOM:
    {
      const PLAYLIST::CPlayListPlayer& player{CServiceBroker::GetPlaylistPlayer()};
      const PLAYLIST::Id playlistid{static_cast<int>(info.GetData1())};
      if (info.GetData2() > 0 && playlistid != PLAYLIST::Id::TYPE_NONE)
        value = player.IsShuffled(playlistid);
      else
        value = player.IsShuffled(player.GetCurrentPlaylist());
      return true;
    }
    case PLAYLIST_ISREPEAT:
    {
      const PLAYLIST::CPlayListPlayer& player{CServiceBroker::GetPlaylistPlayer()};
      const PLAYLIST::Id playlistid{static_cast<int>(info.GetData1())};
      if (info.GetData2() > 0 && playlistid != PLAYLIST::Id::TYPE_NONE)
        value = (player.GetRepeat(playlistid) == PLAYLIST::RepeatState::ALL);
      else
        value = player.GetRepeat(player.GetCurrentPlaylist()) == PLAYLIST::RepeatState::ALL;
      return true;
    }
    case PLAYLIST_ISREPEATONE:
    {
      const PLAYLIST::CPlayListPlayer& player{CServiceBroker::GetPlaylistPlayer()};
      const PLAYLIST::Id playlistid{static_cast<int>(info.GetData1())};
      if (info.GetData2() > 0 && playlistid != PLAYLIST::Id::TYPE_NONE)
        value = (player.GetRepeat(playlistid) == PLAYLIST::RepeatState::ONE);
      else
        value = player.GetRepeat(player.GetCurrentPlaylist()) == PLAYLIST::RepeatState::ONE;
      return true;
    }

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // PLAYER_PROCESS_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case PLAYER_PROCESS_VIDEOHWDECODER:
      value = CServiceBroker::GetDataCacheCore().IsVideoHwDecoder();
      return true;

    ///////////////////////////////////////////////////////////////////////////////////////////////
    // LISTITEM_*
    ///////////////////////////////////////////////////////////////////////////////////////////////
    case LISTITEM_ISPLAYING:
    {
      if (item)
      {
        if (item->HasProperty("playlistposition"))
        {
          value = PLAYLIST::Id{item->GetProperty("playlisttype").asInteger32()} ==
                      CServiceBroker::GetPlaylistPlayer().GetCurrentPlaylist() &&
                  static_cast<int>(item->GetProperty("playlistposition").asInteger()) ==
                      CServiceBroker::GetPlaylistPlayer().GetCurrentItemIdx();
          return true;
        }
        else if (item->HasProperty("isplaying"))
        {
          // Allow the "isplaying" property to override the default behavior
          // of always selecting an item if its path matches the currently
          // playing file path
          value = item->GetProperty("isplaying").asBoolean();
        }
        else if (m_currentItem && !m_currentItem->GetPath().empty())
        {
          if (!g_application.m_strPlayListFile.empty())
          {
            //playlist file that is currently playing or the playlistitem that is currently playing.
            value =
                item->IsPath(g_application.m_strPlayListFile) || m_currentItem->IsSamePath(item);
          }
          else
          {
            value = m_currentItem->IsSamePath(item);
          }
          return true;
        }
      }
      break;
    }
    default:
      break;
  }

  return false;
}

std::string CPlayerGUIInfo::GetContentRanges(int iInfo) const
{
  std::string values;

  CDataCacheCore& data = CServiceBroker::GetDataCacheCore();
  std::vector<std::pair<float, float>> ranges;

  std::time_t start;
  int64_t current;
  int64_t min;
  int64_t max;
  data.GetPlayTimes(start, current, min, max);

  std::time_t duration = max - start * 1000;
  if (duration > 0)
  {
    switch (iInfo)
    {
      case PLAYER_EDITLIST:
        ranges = GetEditList(data, duration);
        break;
      case PLAYER_CUTS:
        ranges = GetCuts(data, duration);
        break;
      case PLAYER_SCENE_MARKERS:
        ranges = GetSceneMarkers(data, duration);
        break;
      case PLAYER_CHAPTERS:
        ranges = GetChapters(data, duration);
        break;
      case PLAYER_BOOKMARKS:
        ranges = GetBookmarks(data, duration);
        break;
      default:
        CLog::Log(LOGERROR, "CPlayerGUIInfo::GetContentRanges({}) - unhandled guiinfo", iInfo);
        break;
    }

    // create csv string from ranges
    for (const auto& [rangeBegin, rangeEnd] : ranges)
      values += StringUtils::Format("{:.5f},{:.5f},", rangeBegin, rangeEnd);

    if (!values.empty())
      values.pop_back(); // remove trailing comma
  }

  return values;
}

std::vector<std::pair<float, float>> CPlayerGUIInfo::GetEditList(const CDataCacheCore& data,
                                                                 std::time_t duration) const
{
  std::vector<std::pair<float, float>> ranges;

  if (duration == 0)
    return ranges;

  const std::vector<EDL::Edit>& edits = data.GetEditList();
  for (const auto& edit : edits)
  {
    float editStart = edit.start.count() * 100.0f / duration;
    float editEnd = edit.end.count() * 100.0f / duration;
    ranges.emplace_back(editStart, editEnd);
  }
  return ranges;
}

std::vector<std::pair<float, float>> CPlayerGUIInfo::GetCuts(const CDataCacheCore& data,
                                                             std::time_t duration) const
{
  std::vector<std::pair<float, float>> ranges;

  if (duration == 0)
    return ranges;

  const std::vector<std::chrono::milliseconds>& cuts = data.GetCuts();
  float lastMarker = 0.0f;
  for (const auto& cut : cuts)
  {
    float marker = static_cast<float>(cut.count()) * 100.0f / static_cast<float>(duration);

    if (marker >= 100.0f)
      // Cut at or beyond end, no mark needed
      // Break as cuts stored in time order
      break;

    if (marker != 0.0f)
      ranges.emplace_back(lastMarker, marker);

    lastMarker = marker;
  }
  return ranges;
}

std::vector<std::pair<float, float>> CPlayerGUIInfo::GetSceneMarkers(const CDataCacheCore& data,
                                                                     std::time_t duration) const
{
  std::vector<std::pair<float, float>> ranges;

  if (duration == 0)
    return ranges;

  const std::vector<std::chrono::milliseconds>& scenes = data.GetSceneMarkers();
  float lastMarker = 0.0f;
  for (const auto& scene : scenes)
  {
    float marker = scene.count() * 100.0f / duration;
    if (marker != 0)
      ranges.emplace_back(lastMarker, marker);

    lastMarker = marker;
  }
  return ranges;
}

std::vector<std::pair<float, float>> CPlayerGUIInfo::GetChapters(const CDataCacheCore& data,
                                                                 std::time_t duration) const
{
  std::vector<std::pair<float, float>> ranges;

  if (duration == 0)
    return ranges;

  const std::vector<std::pair<std::string, int64_t>>& chapters = data.GetChapters();
  float lastMarker = 0.0f;
  for (const auto& [_, chapterEnd] : chapters)
  {
    const float marker =
        static_cast<float>(chapterEnd * 1000) * 100.0f / static_cast<float>(duration);
    if (marker != 0.0f)
      ranges.emplace_back(lastMarker, marker);

    lastMarker = marker;
  }
  return ranges;
}

std::vector<std::pair<float, float>> CPlayerGUIInfo::GetBookmarks(const CDataCacheCore& data,
                                                                  std::time_t duration) const
{
  std::vector<std::pair<float, float>> ranges;

  if (duration == 0)
    return ranges;

  const std::vector<std::chrono::milliseconds>& bookmarks = data.GetBookmarks();
  float lastMarker = 0.0f;
  for (const auto& scene : bookmarks)
  {
    float marker = scene.count() * 100.0f / duration;
    if (marker != 0)
      ranges.emplace_back(lastMarker, marker);

    lastMarker = marker;
  }
  return ranges;
}
