/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "Monitor.h"

#include "threads/SystemClock.h"

#include <algorithm>
#include <cmath>
#include <limits>

using namespace std::chrono_literals;

namespace XBMCAddon
{
  namespace xbmc
  {
    Monitor::Monitor(): abortEvent(true)
    {
      XBMC_TRACE;
      if (languageHook)
      {
        Id = languageHook->GetAddonId();
        invokerId = languageHook->GetInvokerId();
        languageHook->RegisterMonitorCallback(this);
      }
    }

    void Monitor::AbortNotify()
    {
      XBMC_TRACE;
      abortEvent.Set();
    }

    bool Monitor::waitForAbort(double timeout)
    {
      XBMC_TRACE;
      if (std::isnan(timeout))
        return abortEvent.Signaled();

      const bool infinite = timeout <= 0 || std::isinf(timeout);
      const int timeoutMS = infinite ? 0 : static_cast<int>(std::min(
          std::ceil(timeout * 1000), static_cast<double>(std::numeric_limits<int>::max())));
      if (languageHook)
      {
        const auto duration = timeoutMS <= 0 ? std::chrono::milliseconds::max()
                                             : std::chrono::milliseconds(timeoutMS);
        if (const auto result = languageHook->WaitForMonitorAbort(abortEvent, duration))
          return *result;
      }

      XbmcThreads::EndTime<> endTime{std::chrono::milliseconds(timeoutMS)};

      if (timeoutMS <= 0)
        endTime.SetInfinite();

      while (!endTime.IsTimePast())
      {
        {
          DelayedCallGuard dg(languageHook);
          // A pending sub-millisecond remainder must block, not repeatedly
          // poll the abort event and reacquire the language lock.
          const auto timeout = std::clamp(endTime.GetTimeLeft(), 1ms, 100ms);
          if (abortEvent.Wait(timeout))
            return true;
        }
        if (languageHook)
          languageHook->MakePendingCalls();
      }
      return false;
    }

    bool Monitor::abortRequested()
    {
      XBMC_TRACE;
      return abortEvent.Signaled();
    }

    Monitor::~Monitor()
    {
      XBMC_TRACE;
      deallocating();
      DelayedCallGuard dg(languageHook);
      // we're shutting down so unregister me.
      if (languageHook)
      {
        DelayedCallGuard dc;
        languageHook->UnregisterMonitorCallback(this);
      }
    }
  }
}

