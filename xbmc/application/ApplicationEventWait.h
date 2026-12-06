/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "threads/Event.h"
#include "threads/SingleLock.h"

#include <chrono>
#include <utility>

namespace KODI::APPLICATION
{
// Only use this boundary for a wait that touches no owner-protected state.
// Exit graphics before FrameMove; restore FrameMove before graphics.
// CSingleExit preserves the current thread's recursive ownership depth.
template<typename Wait>
decltype(auto) WaitWithExternalCalls(CCriticalSection& frameMove,
                                    CCriticalSection& graphics,
                                    Wait&& wait)
{
  CSingleExit exitGraphics(graphics);
  CSingleExit exitFrameMove(frameMove);
  return std::forward<Wait>(wait)();
}

inline bool WaitForEventWithExternalCalls(CEvent& event,
                                          std::chrono::milliseconds timeout,
                                          CCriticalSection& frameMove,
                                          CCriticalSection& graphics)
{
  return WaitWithExternalCalls(frameMove, graphics, [&] { return event.Wait(timeout); });
}
} // namespace KODI::APPLICATION
