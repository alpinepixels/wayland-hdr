/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <memory>
#include <functional>
#include <stdint.h>

class CVideoReferenceClock;
class CTestDVDClockPlaybackGenerationAccess;

struct DVDClockTimingSnapshot
{
  double mediaTime{0.0};
  double absoluteTime{0.0};
  double playbackSpeed{1.0};
  double vsyncAdjustment{0.0};
  uint64_t timelineGeneration{0};
  uint64_t playbackStateGeneration{0};
  bool paused{false};
};

class CDVDClock
{
public:

  CDVDClock();
  // Narrow deterministic-time input for clock/scheduler tests. Production callers
  // use the default constructor and Kodi's normal monotonic/vblank reference clock.
  explicit CDVDClock(std::function<int64_t()> testTimeSource);
  ~CDVDClock();

  double GetClock(bool interpolated = true);
  double GetClock(double& absolute, bool interpolated = true);
  double GetClockWithVsyncAdjust(bool interpolated = true);
  DVDClockTimingSnapshot GetTimingSnapshot(bool interpolated = true);

  double ErrorAdjust(double error, const char* log);
  void Discontinuity(double clock, double absolute);
  void Discontinuity(double clock = 0LL)
  {
    Discontinuity(clock, GetAbsoluteClock());
  }

  void Reset();
  void SetSpeed(int iSpeed);
  void SetSpeedAdjust(double adjust);
  double GetSpeedAdjust() const;

  double GetClockSpeed() const; /**< get the current speed of the clock relative normal system time */
  bool IsPlaybackClockPaused();

  void SetTimelineGeneration(uint64_t generation);
  uint64_t GetTimelineGeneration() const;

  /* tells clock at what framerate video is, to  *
   * allow it to adjust speed for a better match */
  int UpdateFramerate(double fps, double* interval = NULL);

  void SetMaxSpeedAdjust(double speed);

  double GetAbsoluteClock(bool interpolated = true);
  double GetFrequency() { return (double)m_systemFrequency ; }

  bool GetClockInfo(int& MissedVblanks, double& ClockSpeed, double& RefreshRate) const;
  void SetVsyncAdjust(double adjustment);
  double GetVsyncAdjust();

  void Pause(bool pause);
  bool IsPaused() const;
  void Advance(double time);

protected:
  friend class CTestDVDClockPlaybackGenerationAccess;

  bool SetSpeedLocked(int speed);
  void RecordReferenceClockSpeedChange(bool effectiveSpeedChanged);
  double SystemToAbsolute(int64_t system) const;
  int64_t AbsoluteToSystem(double absolute) const;
  double SystemToPlaying(int64_t system);

  mutable CCriticalSection m_critSection;
  int64_t m_systemUsed;
  int64_t m_startClock;
  int64_t m_pauseClock;
  double m_iDisc;
  bool m_bReset;
  bool m_paused;
  int m_speedAfterPause;
  std::unique_ptr<CVideoReferenceClock> m_videoRefClock;

  int64_t m_systemFrequency;
  int64_t m_systemOffset;
  CCriticalSection m_systemsection;

  int64_t m_systemAdjust;
  int64_t m_lastSystemTime;
  double m_speedAdjust;
  double m_vSyncAdjust;
  double m_frameTime;

  uint64_t m_timelineGeneration{0};
  uint64_t m_playbackStateGeneration{1};

  double m_maxspeedadjust;

  CCriticalSection m_speedsection;
};
