/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "threads/Event.h"
#include "threads/SingleLock.h"

#include <chrono>

namespace KODI::APPLICATION
{
// Only use this boundary for an event wait that touches no application or GUI
// state. Exit graphics before FrameMove; restore FrameMove before graphics.
// CSingleExit preserves the current thread's recursive ownership depth.
inline bool WaitForEventWithExternalCalls(CEvent& event,
                                          std::chrono::milliseconds timeout,
                                          CCriticalSection& frameMove,
                                          CCriticalSection& graphics)
{
  CSingleExit exitGraphics(graphics);
  CSingleExit exitFrameMove(frameMove);
  return event.Wait(timeout);
}
} // namespace KODI::APPLICATION
