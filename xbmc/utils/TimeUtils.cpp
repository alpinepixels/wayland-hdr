/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "TimeUtils.h"

#include "ServiceBroker.h"
#include "XBDateTime.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <cmath>
#include <optional>

#if defined(TARGET_DARWIN)
#include <mach/mach_time.h>
#include <CoreVideo/CVHostTime.h>
#elif defined(TARGET_WINDOWS)
#include <windows.h>
#else
#include <time.h>
#endif

namespace
{
auto startTime = std::chrono::steady_clock::now();
}

int64_t CurrentHostCounter(void)
{
#if defined(TARGET_DARWIN)
  return( (int64_t)CVGetCurrentHostTime() );
#elif defined(TARGET_WINDOWS)
  LARGE_INTEGER PerformanceCount;
  QueryPerformanceCounter(&PerformanceCount);
  return( (int64_t)PerformanceCount.QuadPart );
#else
  struct timespec now = {};
#if defined(TARGET_ANDROID) || defined(TARGET_WASM)
  clock_gettime(CLOCK_MONOTONIC, &now);
#else
  clock_gettime(CLOCK_MONOTONIC_RAW, &now);
#endif
  return ((int64_t)now.tv_sec * 1000000000L) + now.tv_nsec;
#endif
}

int64_t CurrentHostFrequency(void)
{
#if defined(TARGET_DARWIN)
  return( (int64_t)CVGetHostClockFrequency() );
#elif defined(TARGET_WINDOWS)
  LARGE_INTEGER Frequency;
  QueryPerformanceFrequency(&Frequency);
  return( (int64_t)Frequency.QuadPart );
#else
  return( (int64_t)1000000000L );
#endif
}

unsigned int CTimeUtils::frameTime = 0;
int64_t CTimeUtils::frameTimeNs = 0;

int64_t CTimeUtils::NextFrameTimeNs(int64_t frameTimeNs, int64_t nowNs, int64_t stepNs)
{
  if (stepNs <= 0 || frameTimeNs >= nowNs)
    return frameTimeNs;
  const int64_t steps = (nowNs - frameTimeNs + stepNs - 1) / stepNs;
  return frameTimeNs + steps * stepNs;
}

double CTimeUtils::passPhaseCos = 1.0;
double CTimeUtils::passPhaseSin = 0.0;
bool CTimeUtils::passPhaseKnown = false;

int64_t CTimeUtils::PassClusterTimeNs(int64_t nowNs,
                                      int64_t sinceVblankNs,
                                      int64_t refreshNs,
                                      int64_t meanPhaseNs)
{
  if (refreshNs <= 0 || sinceVblankNs < 0 || sinceVblankNs >= refreshNs)
    return nowNs;
  // Offset of this pass from the typical phase, wrapped to [-refresh/2, refresh/2).
  int64_t offsetNs = (sinceVblankNs - meanPhaseNs) % refreshNs;
  if (offsetNs < 0)
    offsetNs += refreshNs;
  if (offsetNs >= refreshNs - refreshNs / 2)
    offsetNs -= refreshNs;
  return nowNs - offsetNs;
}

void CTimeUtils::UpdateFrameTime(bool flip)
{
  // The frame time advances in whole refreshes. A refresh used to be counted in whole
  // milliseconds, which truncates 8.33 ms to 8 ms at 120 Hz (16.67 to 16 at 60 Hz): the frame
  // time then fell a step behind every 25 refreshes and caught up with a double step, so GUI
  // animations jumped about five times a second at 120 Hz. Counting in nanoseconds keeps every
  // advance to one refresh; only the reported milliseconds are rounded.
  //
  // Several render passes can run per refresh. A step boundary that falls among the passes of a
  // refresh gives one presented frame a repeated animation position and the next a skipped one.
  // Where the display grid is known, the boundary is instead placed half a refresh from where the
  // passes actually run, learned as a running mean of their phase: SDR presents from a pass
  // mid-refresh, PQ around the vblank, so no fixed boundary suits both. Every pass of a refresh
  // then gets the same time and consecutive refreshes differ by exactly one refresh. The steady
  // clock and the presentation clock are both the monotonic clock, so the phase applies directly.
  const auto now = std::chrono::steady_clock::now();
  const int64_t nowNs =
      std::chrono::duration_cast<std::chrono::nanoseconds>(now - startTime).count();
  auto* winSystem = CServiceBroker::GetWinSystem();
  const auto phase = winSystem ? winSystem->GetPresentationRefreshPhase() : std::nullopt;
  if (phase && phase->refreshNs > 0)
  {
    constexpr double PI = 3.14159265358979323846;
    constexpr double PHASE_SMOOTHING = 0.05;
    const double refresh = static_cast<double>(phase->refreshNs);
    const double angle = 2.0 * PI * static_cast<double>(phase->sinceVblankNs) / refresh;
    if (!passPhaseKnown)
    {
      passPhaseCos = std::cos(angle);
      passPhaseSin = std::sin(angle);
      passPhaseKnown = true;
    }
    else
    {
      passPhaseCos += PHASE_SMOOTHING * (std::cos(angle) - passPhaseCos);
      passPhaseSin += PHASE_SMOOTHING * (std::sin(angle) - passPhaseSin);
    }
    double meanAngle = std::atan2(passPhaseSin, passPhaseCos);
    if (meanAngle < 0.0)
      meanAngle += 2.0 * PI;
    const auto meanPhaseNs = static_cast<int64_t>(meanAngle / (2.0 * PI) * refresh);
    // Never step back, including when the grid first becomes known.
    frameTimeNs = std::max(frameTimeNs, PassClusterTimeNs(nowNs, phase->sinceVblankNs,
                                                          phase->refreshNs, meanPhaseNs));
  }
  else
  {
    const float fps = winSystem ? winSystem->GetGfxContext().GetFPS() : 0.0f;
    const int64_t stepNs =
        fps > 0.0f ? static_cast<int64_t>(1'000'000'000.0 / static_cast<double>(fps) + 0.5) : 0;
    frameTimeNs = NextFrameTimeNs(frameTimeNs, nowNs, stepNs);
  }
  // Milliseconds since start, wrapping as the unsigned value always has.
  frameTime = static_cast<unsigned int>(frameTimeNs / 1'000'000);
}

unsigned int CTimeUtils::GetFrameTime()
{
  return frameTime;
}

CDateTime CTimeUtils::GetLocalTime(time_t time)
{
  CDateTime result;

  tm *local;
#ifdef HAVE_LOCALTIME_R
  tm res = {};
  local = localtime_r(&time, &res); // Conversion to local time
#else
  local = localtime(&time); // Conversion to local time
#endif
  /*
   * Microsoft implementation of localtime returns NULL if on or before epoch.
   * http://msdn.microsoft.com/en-us/library/bf12f0hc(VS.80).aspx
   */
  if (local)
    result = *local;
  else
    result = time; // Use the original time as close enough.

  return result;
}

std::string CTimeUtils::WithoutSeconds(const std::string& hhmmss)
{
  return hhmmss.substr(0, 5);
}
