/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/IPlayerCallback.h"
#include "application/PlaybackStatePersistence.h"
#include "threads/Event.h"

#include <memory>

class CApplicationStackHelper;
class CFileItem;

class CApplicationPlayerCallback : public IPlayerCallback
{
public:
  CApplicationPlayerCallback() = default;
  ~CApplicationPlayerCallback() override;
  void DrainPlaybackStatePersistence();
  [[nodiscard]] CPlaybackStatePersistence::ProfileTransition BeginPlaybackPersistenceProfileTransition();
  void PersistNextStackPartBookmark(const std::string& path);

  void OnPlayBackEnded() override;
  void OnPlayBackStarted(const CFileItem& file) override;
  void OnPlayerCloseFile(const CFileItem& file, const CBookmark& bookmark) override;
  void OnPlayerCloseFile(const CFileItem& file,
                         const CBookmark& bookmark,
                         const std::shared_ptr<const CPlaybackCloseContext>& context) override;
  void OnPlayBackPaused() override;
  void OnPlayBackResumed() override;
  void OnPlayBackBuffering(bool buffering) override;
  void OnPlayBackStopped() override;
  void OnPlayBackError() override;
  void OnQueueNextItem() override;
  void OnPlayBackSeek(int64_t iTime, int64_t seekOffset) override;
  void OnPlayBackSeekChapter(int iChapter) override;
  void OnPlayBackSpeedChanged(int iSpeed) override;
  void OnAVChange() override;
  void OnAVStarted(const CFileItem& file) override;
  void OnPlaybackRequestActivated(const PlaybackRequestIdentity& request) override;
  void OnPlayBackStartedForRequest(const CFileItem& file, const PlaybackRequestIdentity& request) override;
  void OnAVStartedForRequest(const CFileItem& file, const PlaybackRequestIdentity& request) override;
  void OnPlayBackEndedForRequest(const PlaybackRequestIdentity& request) override;
  void OnPlayBackStoppedForRequest(const PlaybackRequestIdentity& request) override;
  void OnPlayBackErrorForRequest(const PlaybackRequestIdentity& request) override;
  void OnAVChangeForRequest(const PlaybackRequestIdentity& request) override;
  void RequestVideoSettings(const CFileItem& fileItem) override;
  void StoreVideoSettings(const CFileItem& fileItem, const CVideoSettings& vs) override;
  void OnPlaybackDisplayAdaptationEvidence(
      KODI::WINDOWING::PlaybackVideoContentEvidence evidence,
      bool itemBoundary,
      bool stopped) override;

private:
  CPlaybackStatePersistence m_playbackStatePersistence;
};
