/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>

namespace KODI::GUI
{
// Called under the registry's existing graphics synchronization. A matching
// control block, not an address or window ID, establishes registration identity.
// The owner takes a short-lived pin only for a GUI operation, never for a wait.
template<typename Window>
std::shared_ptr<Window> PinBusyDialogRegistration(const std::weak_ptr<Window>& expected,
                                                  const std::weak_ptr<Window>& current)
{
  if (expected.owner_before(current) || current.owner_before(expected))
    return {};
  return current.lock();
}

// A successful wait consumes the event exactly once. Service is invoked only
// after a timeout and after the caller's wait has restored its ownership.
template<typename Wait, typename Service>
bool WaitForBusyDialogEvent(Wait&& wait, Service&& service)
{
  while (!wait())
  {
    if (!service())
      return false;
  }
  return true;
}
} // namespace KODI::GUI
