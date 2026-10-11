/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDClock.h"

#include "VideoReferenceClock.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "utils/MathUtils.h"
#include "utils/TimeUtils.h"
#include "utils/log.h"

#include <inttypes.h>
#include <math.h>
#include <memory>
#include <mutex>

CDVDClock::CDVDClock() : CDVDClock(std::function<int64_t()>{})
{
}

CDVDClock::CDVDClock(std::function<int64_t()> testTimeSource)
{
  std::unique_lock lock(m_systemsection);

  m_pauseClock = 0;
  m_bReset = true;
  m_paused = false;
  m_speedAfterPause = DVD_PLAYSPEED_PAUSE;
  m_iDisc = 0;
  m_maxspeedadjust = 5.0;
  m_systemAdjust = 0;
  m_speedAdjust = 0;
  m_startClock = 0;
  m_vSyncAdjust = 0;
  m_frameTime = DVD_TIME_BASE / 60.0;

  m_videoRefClock =
      testTimeSource ? std::make_unique<CVideoReferenceClock>(std::move(testTimeSource))
                     : std::make_unique<CVideoReferenceClock>();
  m_lastSystemTime = m_videoRefClock->GetTime();
  m_systemOffset = m_videoRefClock->GetTime();
  m_systemFrequency = CurrentHostFrequency();
  m_systemUsed = m_systemFrequency;
}

CDVDClock::~CDVDClock() = default;

// Returns the current absolute clock in units of DVD_TIME_BASE (usually microseconds).
double CDVDClock::GetAbsoluteClock(bool interpolated /*= true*/)
{
  std::unique_lock lock(m_systemsection);

  int64_t current;
  current = m_videoRefClock->GetTime(interpolated);

  return SystemToAbsolute(current);
}

double CDVDClock::GetClock(bool interpolated /*= true*/)
{
  std::unique_lock lock(m_critSection);

  int64_t current = m_videoRefClock->GetTime(interpolated);
  m_systemAdjust += m_speedAdjust * (current - m_lastSystemTime);
  m_lastSystemTime = current;

  return SystemToPlaying(current);
}

double CDVDClock::GetClock(double& absolute, bool interpolated /*= true*/)
{
  std::unique_lock lock(m_critSection);

  const int64_t current = m_videoRefClock->GetTime(interpolated);

  {
    std::unique_lock systemLock(m_systemsection);
    absolute = SystemToAbsolute(current);
  }

  m_systemAdjust += m_speedAdjust * (current - m_lastSystemTime);
  m_lastSystemTime = current;

  return SystemToPlaying(current);
}

double CDVDClock::GetClockWithVsyncAdjust(bool interpolated /*= true*/)
{
  std::unique_lock lock(m_critSection);
  return GetClock(interpolated) + m_vSyncAdjust;
}

DVDClockTimingSnapshot CDVDClock::GetTimingSnapshot(bool interpolated /*= true*/)
{
  std::unique_lock lock(m_critSection);
  const int64_t current = m_videoRefClock->GetTime(interpolated);

  double absolute;
  {
    std::unique_lock systemLock(m_systemsection);
    absolute = SystemToAbsolute(current);
  }

  m_systemAdjust += m_speedAdjust * (current - m_lastSystemTime);
  m_lastSystemTime = current;

  const double speed = m_videoRefClock->GetSpeed() *
                           (static_cast<double>(m_systemFrequency) / m_systemUsed) +
                       m_speedAdjust;
  return {SystemToPlaying(current), absolute, speed, m_vSyncAdjust, m_timelineGeneration,
          m_playbackStateGeneration, m_pauseClock != 0};
}

void CDVDClock::Reset()
{
  std::unique_lock lock(m_critSection);
  if (m_bReset)
    return;
  m_bReset = true;
  ++m_playbackStateGeneration;
}

void CDVDClock::SetVsyncAdjust(double adjustment)
{
  std::unique_lock lock(m_critSection);
  if (m_vSyncAdjust == adjustment)
    return;
  m_vSyncAdjust = adjustment;
  ++m_playbackStateGeneration;
}

double CDVDClock::GetVsyncAdjust()
{
  std::unique_lock lock(m_critSection);
  return m_vSyncAdjust;
}

void CDVDClock::Pause(bool pause)
{
  std::unique_lock lock(m_critSection);

  if (pause && !m_paused)
  {
    if (!m_pauseClock)
      m_speedAfterPause = m_systemFrequency * DVD_PLAYSPEED_NORMAL / m_systemUsed;
    else
      m_speedAfterPause = DVD_PLAYSPEED_PAUSE;

    SetSpeedLocked(DVD_PLAYSPEED_PAUSE);
    m_paused = true;
    ++m_playbackStateGeneration;
  }
  else if (!pause && m_paused)
  {
    m_paused = false;
    SetSpeedLocked(m_speedAfterPause);
    ++m_playbackStateGeneration;
  }
}

bool CDVDClock::IsPaused() const
{
  std::unique_lock lock(m_critSection);
  return m_pauseClock != 0;
}

void CDVDClock::Advance(double time)
{
  if (!std::isfinite(time))
  {
    CLog::Log(LOGERROR, "CDVDClock::Advance - refusing non-finite adjustment");
    return;
  }

  std::unique_lock lock(m_critSection);

  if (m_pauseClock)
  {
    if (time == 0.0)
      return;
    m_pauseClock += time / DVD_TIME_BASE * m_systemFrequency;
    ++m_playbackStateGeneration;
  }
}

bool CDVDClock::SetSpeedLocked(int iSpeed)
{
  if (m_paused)
  {
    if (m_speedAfterPause == iSpeed)
      return false;
    m_speedAfterPause = iSpeed;
    return true;
  }

  if (iSpeed == DVD_PLAYSPEED_PAUSE)
  {
    if (m_pauseClock)
      return false;
    m_pauseClock = m_videoRefClock->GetTime();

    CLog::Log(LOGWARNING,
              "CLOCKSPEED applied requested={} paused=true pauseClock={}",
              iSpeed,
              m_pauseClock);
    return true;
  }

  int64_t current;
  int64_t newfreq = m_systemFrequency * DVD_PLAYSPEED_NORMAL / iSpeed;

  if (!m_pauseClock && newfreq == m_systemUsed)
    return false;

  current = m_videoRefClock->GetTime();
  if (m_pauseClock)
  {
    m_startClock += current - m_pauseClock;
    m_pauseClock = 0;
  }

  m_startClock =
      current -
      static_cast<int64_t>(
          static_cast<double>(current - m_startClock) * newfreq / m_systemUsed);
  m_systemUsed = newfreq;

  CLog::Log(LOGWARNING,
            "CLOCKSPEED applied requested={} paused=false pauseClock={} systemUsed={}",
            iSpeed,
            m_pauseClock,
            m_systemUsed);
  return true;
}

void CDVDClock::SetSpeed(int iSpeed)
{
  // this will sometimes be a little bit off due to rounding errors, ie clock might jump a
  // bit when changing speed
  std::unique_lock lock(m_critSection);
  if (SetSpeedLocked(iSpeed))
    ++m_playbackStateGeneration;
}

void CDVDClock::SetSpeedAdjust(double adjust)
{
  std::unique_lock lock(m_critSection);

  if (m_speedAdjust == adjust)
    return;

  // Commit elapsed time using the previous adjustment before changing rate.
  GetClock();
  m_speedAdjust = adjust;
  ++m_playbackStateGeneration;

  CLog::Log(LOGDEBUG, "CDVDClock::SetSpeedAdjust - adjusted:{:f}", adjust);
}

double CDVDClock::GetSpeedAdjust() const
{
  std::unique_lock lock(m_critSection);
  return m_speedAdjust;
}

double CDVDClock::ErrorAdjust(double error, const char* log)
{
  std::unique_lock lock(m_critSection);

  double clock, absolute, adjustment;
  clock = GetClock(absolute);

  // skip minor updates while speed adjust is active
  // -> adjusting buffer levels
  if (m_speedAdjust != 0 && std::abs(error) < DVD_MSEC_TO_TIME(100))
  {
    return 0;
  }

  adjustment = error;

  if (m_vSyncAdjust != 0)
  {
    // Audio ahead is more noticeable then audio behind video.
    // Correct if aufio is more than 20ms ahead or more then
    // 27ms behind. In a worst case scenario we switch from
    // 20ms ahead to 21ms behind (for fps of 23.976)
    if (error > 0.02 * DVD_TIME_BASE)
      adjustment = m_frameTime;
    else if (error < -0.027 * DVD_TIME_BASE)
      adjustment = -m_frameTime;
    else
      adjustment = 0;
  }

  if (adjustment == 0)
    return 0;

  Discontinuity(clock+adjustment, absolute);

  CLog::Log(LOGDEBUG, "CDVDClock::ErrorAdjust - {} - error:{:f}, adjusted:{:f}", log, error,
            adjustment);
  return adjustment;
}

void CDVDClock::Discontinuity(double clock, double absolute)
{
  std::unique_lock lock(m_critSection);

  const int64_t startClock = AbsoluteToSystem(absolute);
  const int64_t pauseClock = m_pauseClock ? startClock : 0;
  const bool changed = m_startClock != startClock || m_pauseClock != pauseClock ||
                       m_iDisc != clock || m_bReset || m_systemAdjust != 0 ||
                       m_speedAdjust != 0;

  CLog::Log(LOGWARNING,
            "CLOCK discontinuity pts={} timeline={}",
            clock,
            m_timelineGeneration);
  m_startClock = startClock;
  if(m_pauseClock)
    m_pauseClock = m_startClock;
  m_iDisc = clock;
  m_bReset = false;
  m_systemAdjust = 0;
  m_speedAdjust = 0;
  if (changed)
    ++m_playbackStateGeneration;
}

void CDVDClock::SetMaxSpeedAdjust(double speed)
{
  std::unique_lock lock(m_speedsection);

  m_maxspeedadjust = speed;
}

//returns the refreshrate if the videoreferenceclock is running, -1 otherwise
int CDVDClock::UpdateFramerate(double fps, double* interval /*= NULL*/)
{
  // A non-positive or non-finite rate cannot define a frame interval.
  if (fps <= 0.0 || !std::isfinite(fps))
    return -1;

  {
    std::unique_lock lock(m_critSection);
    m_frameTime = DVD_TIME_BASE / fps;
  }

  //check if the videoreferenceclock is running, will return -1 if not
  double rate = m_videoRefClock->GetRefreshRate(interval);

  if (rate <= 0.0 || !std::isfinite(rate))
    return -1;

  std::unique_lock lock(m_speedsection);

  double weight = (rate * 2.0) / fps;

  // Set the speed of the video reference clock based on fps, refresh rate,
  // and the maximum speed adjustment allowed by the user.
  const int roundedWeight = MathUtils::round_int(weight);
  if (m_maxspeedadjust > 0.05 && roundedWeight > 0)
  {
    const double weightRatio = weight / roundedWeight;
    if (weightRatio < 1.0 + m_maxspeedadjust / 100.0 &&
        weightRatio > 1.0 - m_maxspeedadjust / 100.0)
    {
      weight = roundedWeight;
    }
  }
  const double speed = (rate * 2.0) / (fps * weight);
  lock.unlock();

  {
    // Publish the reference-clock rate and its invalidation generation as one
    // timing-snapshot transaction.
    std::unique_lock stateLock(m_critSection);
    RecordReferenceClockSpeedChange(m_videoRefClock->SetSpeed(speed));
  }

  return rate;
}

void CDVDClock::RecordReferenceClockSpeedChange(bool effectiveSpeedChanged)
{
  if (!effectiveSpeedChanged)
    return;

  std::unique_lock stateLock(m_critSection);
  ++m_playbackStateGeneration;
}

bool CDVDClock::GetClockInfo(int& MissedVblanks, double& ClockSpeed, double& RefreshRate) const
{
  return m_videoRefClock->GetClockInfo(MissedVblanks, ClockSpeed, RefreshRate);
}

double CDVDClock::SystemToAbsolute(int64_t system) const
{
  return DVD_TIME_BASE * (double)(system - m_systemOffset) / m_systemFrequency;
}

int64_t CDVDClock::AbsoluteToSystem(double absolute) const
{
  return (int64_t)(absolute / DVD_TIME_BASE * m_systemFrequency) + m_systemOffset;
}

double CDVDClock::SystemToPlaying(int64_t system)
{
  int64_t current;

  if (m_bReset)
  {
    m_startClock = system;
    m_systemUsed = m_systemFrequency;
    if(m_pauseClock)
      m_pauseClock = m_startClock;
    m_iDisc = 0;
    m_systemAdjust = 0;
    m_speedAdjust = 0;
    m_vSyncAdjust = 0;
    m_bReset = false;
  }

  if (m_pauseClock)
    current = m_pauseClock;
  else
    current = system;

  return DVD_TIME_BASE * (double)(current - m_startClock + m_systemAdjust) / m_systemUsed + m_iDisc;
}
void CDVDClock::SetTimelineGeneration(uint64_t generation)
{
  std::unique_lock lock(m_critSection);
  m_timelineGeneration = generation;
}

uint64_t CDVDClock::GetTimelineGeneration() const
{
  std::unique_lock lock(m_critSection);
  return m_timelineGeneration;
}

double CDVDClock::GetClockSpeed() const
{
  std::unique_lock lock(m_critSection);

  double speed = (double)m_systemFrequency / m_systemUsed;
  return m_videoRefClock->GetSpeed() * speed + m_speedAdjust;
}

bool CDVDClock::IsPlaybackClockPaused()
{
  std::unique_lock lock(m_critSection);
  return m_pauseClock != 0;
}
