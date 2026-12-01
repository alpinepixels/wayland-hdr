/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DataCacheCore.h"

#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "cores/EdlEdit.h"

#include <chrono>
#include <mutex>
#include <utility>

CDataCacheCore::CDataCacheCore()
  : m_playerVideoInfo{}, m_playerAudioInfo{}, m_contentInfo{}, m_stateInfo{}
{
}

CDataCacheCore::~CDataCacheCore() = default;

CDataCacheCore& CDataCacheCore::GetInstance()
{
  return CServiceBroker::GetDataCacheCore();
}

void CDataCacheCore::Reset()
{
  bool hadGuiState = false;
  {
    std::unique_lock lock(m_stateSection);
    hadGuiState = m_stateInfo.m_lastSeekTime != std::chrono::steady_clock::time_point{} ||
                  m_stateInfo.m_stateSeeking || m_stateInfo.m_speed != 1.0f;
    m_stateInfo = {};
    m_timeInfo = {};
    m_playerStateChanged = false;
  }
  if (hadGuiState)
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
  {
    std::unique_lock lock(m_videoPlayerSection);
    m_playerVideoInfo = {};
  }
  m_hasAVInfoChanges = false;
  {
    std::unique_lock lock(m_renderSection);
    m_renderInfo = {};
  }
  {
    std::unique_lock lock(m_contentSection);
    m_contentInfo.Reset();
  }
}

void CDataCacheCore::ResetAudioCache()
{
  {
    std::unique_lock lock(m_audioPlayerSection);
    m_playerAudioInfo = {};
  }
}

namespace
{
void PublishAVInfoChange(std::atomic_bool& pending)
{
  // Coalesce until the GUI owner consumes the obligation. Publish before waking;
  // a change racing with consumption must remain pending for the next pass.
  if (!pending.exchange(true))
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}
} // namespace

bool CDataCacheCore::HasAVInfoChanges()
{
  return m_hasAVInfoChanges.exchange(false);
}

void CDataCacheCore::SignalVideoInfoChange()
{
  PublishAVInfoChange(m_hasAVInfoChanges);
}

void CDataCacheCore::SignalAudioInfoChange()
{
  PublishAVInfoChange(m_hasAVInfoChanges);
}

void CDataCacheCore::SignalSubtitleInfoChange()
{
  PublishAVInfoChange(m_hasAVInfoChanges);
}

void CDataCacheCore::SetVideoDecoderName(std::string name, bool isHw)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.decoderName = std::move(name);
  m_playerVideoInfo.isHwDecoder = isHw;
}

std::string CDataCacheCore::GetVideoDecoderName()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.decoderName;
}

bool CDataCacheCore::IsVideoHwDecoder()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.isHwDecoder;
}


void CDataCacheCore::SetVideoDeintMethod(std::string method)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.deintMethod = std::move(method);
}

std::string CDataCacheCore::GetVideoDeintMethod()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.deintMethod;
}

void CDataCacheCore::SetVideoPixelFormat(std::string pixFormat)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.pixFormat = std::move(pixFormat);
}

std::string CDataCacheCore::GetVideoPixelFormat()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.pixFormat;
}

void CDataCacheCore::SetVideoStereoMode(std::string mode)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.stereoMode = std::move(mode);
}

std::string CDataCacheCore::GetVideoStereoMode()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.stereoMode;
}

void CDataCacheCore::SetVideoDimensions(int width, int height)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.width = width;
  m_playerVideoInfo.height = height;
}

int CDataCacheCore::GetVideoWidth()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.width;
}

int CDataCacheCore::GetVideoHeight()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.height;
}

void CDataCacheCore::SetVideoLiveBitRate(int bitRate)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.liveBitRate = bitRate;
}

int CDataCacheCore::GetVideoLiveBitRate()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.liveBitRate;
}

void CDataCacheCore::SetVideoQueueLevel(int level)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.queueLevel = level;
}

int CDataCacheCore::GetVideoQueueLevel()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.queueLevel;
}

void CDataCacheCore::SetVideoQueueDataLevel(int level)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.queueDataLevel = level;
}

int CDataCacheCore::GetVideoQueueDataLevel()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.queueDataLevel;
}

void CDataCacheCore::SetVideoFps(float fps)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.fps = fps;
}

float CDataCacheCore::GetVideoFps()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.fps;
}

void CDataCacheCore::SetVideoDAR(float dar)
{
  std::unique_lock lock(m_videoPlayerSection);

  m_playerVideoInfo.dar = dar;
}

float CDataCacheCore::GetVideoDAR()
{
  std::unique_lock lock(m_videoPlayerSection);

  return m_playerVideoInfo.dar;
}

void CDataCacheCore::SetVideoInterlaced(bool isInterlaced)
{
  std::unique_lock lock(m_videoPlayerSection);
  m_playerVideoInfo.m_isInterlaced = isInterlaced;
}

bool CDataCacheCore::IsVideoInterlaced()
{
  std::unique_lock lock(m_videoPlayerSection);
  return m_playerVideoInfo.m_isInterlaced;
}

// player audio info
void CDataCacheCore::SetAudioDecoderName(std::string name)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.decoderName = std::move(name);
}

std::string CDataCacheCore::GetAudioDecoderName()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.decoderName;
}

void CDataCacheCore::SetAudioChannels(std::string channels)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.channels = std::move(channels);
}

std::string CDataCacheCore::GetAudioChannels()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.channels;
}

void CDataCacheCore::SetAudioSampleRate(int sampleRate)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.sampleRate = sampleRate;
}

int CDataCacheCore::GetAudioSampleRate()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.sampleRate;
}

void CDataCacheCore::SetAudioBitsPerSample(int bitsPerSample)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.bitsPerSample = bitsPerSample;
}

int CDataCacheCore::GetAudioBitsPerSample()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.bitsPerSample;
}

// player subtitle info
void CDataCacheCore::SetSubtitleDecoderName(std::string name)
{
  std::unique_lock lock(m_subtitlePlayerSection);

  m_playerSubtitleInfo.m_decoderName = std::move(name);
}

std::string CDataCacheCore::GetSubtitleDecoderName()
{
  std::unique_lock lock(m_subtitlePlayerSection);

  return m_playerSubtitleInfo.m_decoderName;
}

void CDataCacheCore::SetAudioLiveBitRate(int bitRate)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.liveBitRate = bitRate;
}

int CDataCacheCore::GetAudioLiveBitRate()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.liveBitRate;
}

void CDataCacheCore::SetAudioQueueLevel(int level)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.queueLevel = level;
}

int CDataCacheCore::GetAudioQueueLevel()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.queueLevel;
}

void CDataCacheCore::SetAudioQueueDataLevel(int level)
{
  std::unique_lock lock(m_audioPlayerSection);

  m_playerAudioInfo.queueDataLevel = level;
}

int CDataCacheCore::GetAudioQueueDataLevel()
{
  std::unique_lock lock(m_audioPlayerSection);

  return m_playerAudioInfo.queueDataLevel;
}

void CDataCacheCore::SetEditList(const std::vector<EDL::Edit>& editList)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetEditList(editList);
}

const std::vector<EDL::Edit>& CDataCacheCore::GetEditList() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetEditList();
}

void CDataCacheCore::SetCuts(const std::vector<std::chrono::milliseconds>& cuts)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetCuts(cuts);
}

const std::vector<std::chrono::milliseconds>& CDataCacheCore::GetCuts() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetCuts();
}

void CDataCacheCore::SetSceneMarkers(const std::vector<std::chrono::milliseconds>& sceneMarkers)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetSceneMarkers(sceneMarkers);
}

const std::vector<std::chrono::milliseconds>& CDataCacheCore::GetSceneMarkers() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetSceneMarkers();
}

void CDataCacheCore::SetChapters(const std::vector<std::pair<std::string, int64_t>>& chapters)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetChapters(chapters);
}

const std::vector<std::pair<std::string, int64_t>>& CDataCacheCore::GetChapters() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetChapters();
}

void CDataCacheCore::SetBookmarks(const std::vector<std::chrono::milliseconds>& bookmarks)
{
  std::unique_lock lock(m_contentSection);
  m_contentInfo.SetBookmarks(bookmarks);
}

const std::vector<std::chrono::milliseconds>& CDataCacheCore::GetBookmarks() const
{
  std::unique_lock lock(m_contentSection);
  return m_contentInfo.GetBookmarks();
}

void CDataCacheCore::SetRenderClockSync(bool enable)
{
  std::unique_lock lock(m_renderSection);

  m_renderInfo.m_isClockSync = enable;
}

bool CDataCacheCore::IsRenderClockSync()
{
  std::unique_lock lock(m_renderSection);

  return m_renderInfo.m_isClockSync;
}

// player states
void CDataCacheCore::SeekFinished(int64_t offset)
{
  {
    std::unique_lock lock(m_stateSection);
    m_stateInfo.m_lastSeekTime = std::chrono::steady_clock::now();
    m_stateInfo.m_lastSeekOffset = offset;
  }
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
}

int64_t CDataCacheCore::GetSeekOffSet() const
{
  std::unique_lock lock(m_stateSection);
  return m_stateInfo.m_lastSeekOffset;
}

bool CDataCacheCore::HasPerformedSeek(int64_t lastSecondInterval) const
{
  return RecentSeekDeadline(lastSecondInterval).has_value();
}

std::optional<std::chrono::steady_clock::time_point> CDataCacheCore::RecentSeekDeadline(
    int64_t lastSecondInterval) const
{
  using Clock = std::chrono::steady_clock;
  std::unique_lock lock(m_stateSection);
  if (lastSecondInterval <= 0 || m_stateInfo.m_lastSeekTime == Clock::time_point{})
    return std::nullopt;
  const auto maximum = std::chrono::duration_cast<std::chrono::seconds>(
      Clock::time_point::max() - m_stateInfo.m_lastSeekTime).count();
  const auto deadline = lastSecondInterval > maximum
                            ? Clock::time_point::max()
                            : m_stateInfo.m_lastSeekTime + std::chrono::seconds(lastSecondInterval);
  return Clock::now() < deadline ? std::optional<Clock::time_point>{deadline} : std::nullopt;
}

void CDataCacheCore::SetStateSeeking(bool active)
{
  std::unique_lock lock(m_stateSection);

  if (m_stateInfo.m_stateSeeking == active)
    return;

  m_stateInfo.m_stateSeeking = active;
  m_playerStateChanged = true;
  lock.unlock();
  if (auto port = CServiceBroker::GetAppPort())
    port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
}

bool CDataCacheCore::IsSeeking()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_stateSeeking;
}

void CDataCacheCore::SetSpeed(float tempo, float speed)
{
  std::unique_lock lock(m_stateSection);

  const bool speedChanged = m_stateInfo.m_speed != speed;
  m_stateInfo.m_tempo = tempo;
  m_stateInfo.m_speed = speed;
  lock.unlock();
  if (speedChanged)
  {
    if (auto port = CServiceBroker::GetAppPort())
      port->NotifyWorkAvailable(ApplicationWakeReason::GUI_STATE);
  }
}

float CDataCacheCore::GetSpeed()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_speed;
}

float CDataCacheCore::GetTempo()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_tempo;
}

void CDataCacheCore::SetFrameAdvance(bool fa)
{
  std::unique_lock lock(m_stateSection);

  m_stateInfo.m_frameAdvance = fa;
}

bool CDataCacheCore::IsFrameAdvance()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_frameAdvance;
}

bool CDataCacheCore::IsPlayerStateChanged()
{
  std::unique_lock lock(m_stateSection);

  bool ret(m_playerStateChanged);
  m_playerStateChanged = false;

  return ret;
}

void CDataCacheCore::SetGuiRender(bool gui)
{
  std::unique_lock lock(m_stateSection);

  m_stateInfo.m_renderGuiLayer = gui;
  m_playerStateChanged = true;
}

bool CDataCacheCore::GetGuiRender()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_renderGuiLayer;
}

void CDataCacheCore::SetVideoRender(bool video)
{
  std::unique_lock lock(m_stateSection);

  m_stateInfo.m_renderVideoLayer = video;
  m_playerStateChanged = true;
}

bool CDataCacheCore::GetVideoRender()
{
  std::unique_lock lock(m_stateSection);

  return m_stateInfo.m_renderVideoLayer;
}

void CDataCacheCore::SetPlayTimes(time_t start, int64_t current, int64_t min, int64_t max)
{
  std::unique_lock lock(m_stateSection);
  m_timeInfo.m_startTime = start;
  m_timeInfo.m_time = current;
  m_timeInfo.m_timeMin = min;
  m_timeInfo.m_timeMax = max;
}

bool CDataCacheCore::SetPlayTimes(const PlaybackTimeSnapshot& snapshot)
{
  std::unique_lock lock(m_stateSection);

  if (snapshot.timelineGeneration < m_timeInfo.m_timelineGeneration)
    return false;

  if (snapshot.timelineGeneration == m_timeInfo.m_timelineGeneration &&
      snapshot.playbackStateGeneration < m_timeInfo.m_playbackStateGeneration)
  {
    return false;
  }

  m_timeInfo.m_startTime = snapshot.startTime;
  m_timeInfo.m_time = snapshot.current;
  m_timeInfo.m_timeMin = snapshot.min;
  m_timeInfo.m_timeMax = snapshot.max;
  m_timeInfo.m_timelineGeneration = snapshot.timelineGeneration;
  m_timeInfo.m_playbackStateGeneration = snapshot.playbackStateGeneration;

  return true;
}

void CDataCacheCore::GetPlayTimes(time_t &start, int64_t &current, int64_t &min, int64_t &max)
{
  std::unique_lock lock(m_stateSection);
  start = m_timeInfo.m_startTime;
  current = m_timeInfo.m_time;
  min = m_timeInfo.m_timeMin;
  max = m_timeInfo.m_timeMax;
}

PlaybackTimeSnapshot CDataCacheCore::GetPlayTimesSnapshot()
{
  std::unique_lock lock(m_stateSection);

  return {
      m_timeInfo.m_startTime,
      m_timeInfo.m_time,
      m_timeInfo.m_timeMin,
      m_timeInfo.m_timeMax,
      m_timeInfo.m_timelineGeneration,
      m_timeInfo.m_playbackStateGeneration,
  };
}

time_t CDataCacheCore::GetStartTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeInfo.m_startTime;
}

int64_t CDataCacheCore::GetPlayTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeInfo.m_time;
}

int64_t CDataCacheCore::GetMinTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeInfo.m_timeMin;
}

int64_t CDataCacheCore::GetMaxTime()
{
  std::unique_lock lock(m_stateSection);
  return m_timeInfo.m_timeMax;
}

float CDataCacheCore::GetPlayPercentage()
{
  std::unique_lock lock(m_stateSection);

  // Note: To calculate accurate percentage, all time data must be consistent,
  //       which is the case for data cache core. Calculation can not be done
  //       outside of data cache core or a possibility to lock the data cache
  //       core from outside would be needed.
  int64_t iTotalTime = m_timeInfo.m_timeMax - m_timeInfo.m_timeMin;
  if (iTotalTime <= 0)
    return 0;

  return m_timeInfo.m_time * 100 / static_cast<float>(iTotalTime);
}
