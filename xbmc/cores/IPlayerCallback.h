/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoSettings.h"
#include "threads/Event.h"
#include "windowing/DisplayAdaptation.h"

#include <stdint.h>
#include <atomic>
#include <memory>

class CFileItem;
class CBookmark;
struct CPlaybackCloseContext;

// Identity of one admitted-to-preparation playback attempt, not a media path or a core.
// Copies retain identity across queueing; a fresh request receives a distinct allocation.
struct CPlaybackRequestIdentity final
{
  enum class StartupCompletion
  {
    PENDING,
    AV_STARTED,
    TERMINAL,
    SUPERSEDED,
    ADMISSION_CLOSED
  };

  // The first resolution is sticky. In particular a delayed GUI start must
  // never reset a completed or retired request. Completion is not necessarily
  // AV readiness (terminal, supersession and shutdown also release a waiter).
  void ResolveStartupWait(StartupCompletion completion) const
  {
    if (completion == StartupCompletion::PENDING)
      return;
    auto expected = StartupCompletion::PENDING;
    if (m_startupCompletion.compare_exchange_strong(expected, completion))
      m_startupWait.Set();
  }

  [[nodiscard]] StartupCompletion GetStartupCompletion() const noexcept
  {
    return m_startupCompletion.load(std::memory_order_acquire);
  }

  // The existing busy dialog borrows this event while retaining the identity.
  // It may wait on it, but must never reset or signal it directly.
  [[nodiscard]] CEvent& GetStartupWaitEvent() const noexcept { return m_startupWait; }

private:
  mutable std::atomic<StartupCompletion> m_startupCompletion{StartupCompletion::PENDING};
  mutable CEvent m_startupWait{true, false};
};
using PlaybackRequestIdentity = std::shared_ptr<const CPlaybackRequestIdentity>;

class IPlayerCallback
{
public:
  virtual ~IPlayerCallback() = default;
  virtual void OnPlayBackEnded() = 0;
  virtual void OnPlayBackStarted(const CFileItem &file) = 0;
  virtual void OnPlayerCloseFile(const CFileItem& file, const CBookmark& bookmark) {}
  virtual void OnPlayerCloseFile(const CFileItem& file,
                                 const CBookmark& bookmark,
                                 const std::shared_ptr<const CPlaybackCloseContext>& context)
  {
    OnPlayerCloseFile(file, bookmark);
  }
  virtual void OnPlayBackPaused() {}
  virtual void OnPlayBackResumed() {}
  virtual void OnPlayBackBuffering(bool buffering) {}
  virtual void OnPlayBackStopped() = 0;
  virtual void OnPlayBackError() = 0;
  virtual void OnQueueNextItem() = 0;
  virtual void OnPlayBackSeek(int64_t iTime, int64_t seekOffset) {}
  virtual void OnPlayBackSeekChapter(int iChapter) {}
  virtual void OnPlayBackSpeedChanged(int iSpeed) {}
  virtual void OnAVChange() {}
  virtual void OnAVStarted(const CFileItem& file) {}
  // Actual producer activation, before any start notification is queued. A queued
  // replacement alone does not transfer notification authority.
  virtual void OnPlaybackRequestActivated(const PlaybackRequestIdentity& request) {}
  // Request-aware lifecycle notifications. Legacy cores and callback recipients retain
  // their existing contract until they are migrated. Identity is captured at production,
  // not inferred by the recipient from the current item or player.
  virtual void OnPlayBackStartedForRequest(const CFileItem& file, const PlaybackRequestIdentity& request)
  {
    OnPlayBackStarted(file);
  }
  virtual void OnAVStartedForRequest(const CFileItem& file, const PlaybackRequestIdentity& request)
  {
    OnAVStarted(file);
  }
  virtual void OnPlayBackEndedForRequest(const PlaybackRequestIdentity& request)
  {
    OnPlayBackEnded();
  }
  virtual void OnPlayBackStoppedForRequest(const PlaybackRequestIdentity& request)
  {
    OnPlayBackStopped();
  }
  virtual void OnPlayBackErrorForRequest(const PlaybackRequestIdentity& request)
  {
    OnPlayBackError();
  }
  virtual void OnAVChangeForRequest(const PlaybackRequestIdentity& request)
  {
    OnAVChange();
  }
  virtual void RequestVideoSettings(const CFileItem& fileItem) {}
  virtual void StoreVideoSettings(const CFileItem& fileItem, const CVideoSettings& vs) {}
  //! Thread-safe value notification. The application owner performs all policy and native work.
  virtual void OnPlaybackDisplayAdaptationEvidence(
      KODI::WINDOWING::PlaybackVideoContentEvidence evidence,
      bool itemBoundary,
      bool stopped)
  {
    static_cast<void>(evidence);
    static_cast<void>(itemBoundary);
    static_cast<void>(stopped);
  }
};
