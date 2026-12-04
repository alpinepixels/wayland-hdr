/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <chrono>

// interface for registering into windowing
// to get notified about display events
// interface only, does not control lifetime of the object
class IDispResource
{
public:
  virtual ~IDispResource() = default;

  virtual void OnLostDisplay() {}
  virtual void OnResetDisplay() {}
  virtual void OnAppFocusChange(bool focus) {}
};

class CRenderManager;
namespace KODI::VIDEO
{
struct VideoSelectionDeadline;
}

// interface used by clients to register into render loop
// interface only, does not control lifetime of the object
class IRenderLoop
{
public:
  virtual ~IRenderLoop() = default;

  virtual void FrameMove() = 0;

  // Only the registered client owning this exact media frontier may evaluate it.
  // Unsupported clients retain their ordinary FrameMove cadence.
  virtual bool ProgressOwnerVideoSelection(const CRenderManager*,
                                           const KODI::VIDEO::VideoSelectionDeadline&)
  {
    return false;
  }

  virtual bool ProgressOwnerVideoSelectionAt(
      const CRenderManager* manager,
      const KODI::VIDEO::VideoSelectionDeadline& observation,
      std::chrono::steady_clock::time_point now)
  {
    static_cast<void>(now);
    return ProgressOwnerVideoSelection(manager, observation);
  }
};
