/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoSyncWpPresentation.h"

#include "cores/VideoPlayer/VideoReferenceClock.h"
#include "settings/AdvancedSettings.h"
#include "utils/TimeUtils.h"
#include "utils/log.h"
#include "windowing/wayland/WinSystemWayland.h"

#include <cinttypes>
#include <functional>

using namespace KODI::WINDOWING::WAYLAND;
using namespace std::placeholders;

CVideoSyncWpPresentation::CVideoSyncWpPresentation(CVideoReferenceClock* clock,
                                                   CWinSystemWayland& winSystem)
  : CVideoSync(clock), m_winSystem(winSystem)
{
}

bool CVideoSyncWpPresentation::Setup()
{
  m_stopEvent.Reset();
  m_fps = m_winSystem.GetSyncOutputRefreshRate();

  return true;
}

void CVideoSyncWpPresentation::Run(CEvent& stopEvent)
{
  m_presentationHandler = m_winSystem.RegisterOnPresentationFeedback(std::bind(&CVideoSyncWpPresentation::HandlePresentation, this, _1, _2, _3, _4, _5));

  XbmcThreads::CEventGroup waitGroup{&stopEvent, &m_stopEvent};
  waitGroup.wait();

  m_presentationHandler.Unregister();
}

void CVideoSyncWpPresentation::Cleanup()
{
}

float CVideoSyncWpPresentation::GetFps()
{
  return m_fps;
}

void CVideoSyncWpPresentation::HandlePresentation(timespec tv, std::uint32_t refresh, std::uint32_t syncOutputID, float syncOutputRefreshRate, std::uint64_t msc)
{
  const auto mscUpdate = EvaluatePresentationMsc(msc, m_lastMsc);

  CLog::Log(LOGDEBUG, LOGAVTIMING,
            "VideoSyncWpPresentation: tv {}.{:09} s next refresh in +{} ns (fps {:f}) sync output "
            "id {} fps {:f} msc {} mscdiff {}",
            static_cast<std::uint64_t>(tv.tv_sec), static_cast<std::uint64_t>(tv.tv_nsec), refresh,
            1.0e9 / refresh, syncOutputID, syncOutputRefreshRate, msc,
            mscUpdate.vblanks);

  if (m_fps != syncOutputRefreshRate || (m_syncOutputID != 0 && m_syncOutputID != syncOutputID))
  {
    // Restart if fps changes or sync output changes. This callback belongs to
    // the old reference-clock configuration and must not update it.
    CLog::Log(LOGDEBUG, "fps or sync output changed, restarting Wayland video sync");
    m_stopEvent.Set();
    return;
  }
  m_syncOutputID = syncOutputID;

  if (mscUpdate.state == PresentationMscState::DUPLICATE)
  {
    return;
  }
  if (mscUpdate.state == PresentationMscState::REGRESSED)
  {
    // A sequence reset/regression invalidates the existing vblank phase. Let
    // VideoReferenceClock restart and establish a new baseline.
    CLog::Log(LOGDEBUG, "Wayland presentation sequence regressed, restarting video sync");
    m_stopEvent.Set();
    return;
  }

  m_lastMsc = msc;

  const auto hostTimestamp = m_winSystem.MapPresentationTimestampToHostCounter(tv);
  // The compositor's presentation timestamp is preferable because callback
  // dispatch latency must not become reference-clock phase. If the compositor
  // clock sample is unavailable, retain the established host-observation
  // fallback rather than stopping clock progression.
  m_refClock->UpdateClock(mscUpdate.vblanks,
                          hostTimestamp.value_or(CurrentHostCounter()));
}
