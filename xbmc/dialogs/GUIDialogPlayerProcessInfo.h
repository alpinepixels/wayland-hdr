/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "PlayerInfoAudioSnapshot.h"
#include "PlayerInfoAudioViewModel.h"
#include "PlayerInfoVideoSnapshot.h"
#include "PlayerInfoVideoViewModel.h"
#include "cores/VideoPlayer/FelVideoCapture.h"
#include "guilib/GUIDialog.h"

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class CFileItemList;
class PlayerInfoAudioRefreshStateTestAccess;
class PlayerInfoDialogBindingTestAccess;
class PlayerInfoVideoRefreshStateTestAccess;
class RenderManagerMediaInfoIntegrationTestAccess;

class CGUIDialogPlayerProcessInfo : public CGUIDialog
{
public:
  CGUIDialogPlayerProcessInfo(void);
  ~CGUIDialogPlayerProcessInfo(void) override;

  bool OnAction(const CAction& action) override;
  // All presentation row updates and dialog timers belong to DoProcess, not FrameMove.
  bool NeedsFrameMoveDuringDeferredProcessing() const override { return false; }
  bool HasCompleteDeferredProcessingObservation() const override { return true; }

protected:
  void Open_Internal(bool bProcessRenderLoop, const std::string& param = "") override;
  void OnInitWindow() override;
  void OnDeinitWindow(int nextWindowID) override;
  void DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions) override;

private:
  struct VideoRefreshState
  {
    PlayerInfoVideoSnapshot snapshot;
    PlayerInfoVideoViewModel viewModel;
  };

  struct AudioRefreshState
  {
    PlayerInfoAudioSnapshot snapshot;
    PlayerInfoAudioViewModel viewModel;
  };

  void RefreshVideoState(KODI::VIDEO::VideoPresentationInfo presentation);
  void RefreshAudioState(std::optional<KODI::AUDIO::AudioPresentationInfo> presentation);
  void ResetPresentationBindingFingerprints();
  bool ShouldRefreshPresentationRows(const KODI::VIDEO::VideoPresentationInfo& presentation,
                                     int focusedControl,
                                     std::chrono::steady_clock::time_point now,
                                     bool felCaptureActive,
                                     bool opportunistic = false);
  bool BindPresentationRows();
  bool BindVideoSource();
  bool BindVideoOutput();
  bool BindVideoTechnical();
  bool BindAudioSource();
  bool BindAudioOutput();

  std::optional<std::chrono::steady_clock::time_point> m_nextPresentationRefresh;
  std::optional<int> m_lastPresentationFocus;
  VideoRefreshState m_videoRefresh;
  AudioRefreshState m_audioRefresh;

  std::unique_ptr<CFileItemList> m_videoSourceItems;
  std::unique_ptr<CFileItemList> m_videoOutputItems;
  std::unique_ptr<CFileItemList> m_videoTechnicalItems;
  std::unique_ptr<CFileItemList> m_audioSourceItems;
  std::unique_ptr<CFileItemList> m_audioOutputItems;
  std::optional<std::uint64_t> m_videoSourceFingerprint;
  std::optional<std::uint64_t> m_videoOutputFingerprint;
  std::optional<std::uint64_t> m_videoTechnicalFingerprint;
  std::optional<std::uint64_t> m_audioSourceFingerprint;
  std::optional<std::uint64_t> m_audioOutputFingerprint;
  std::uint64_t m_felCaptureRequestId{};
  std::optional<KODI::VIDEO::FelCaptureAuthority> m_felCaptureAuthority;
  std::shared_ptr<const KODI::VIDEO::FelCaptureSnapshot> m_felCaptureSnapshot;
  std::vector<std::pair<int, std::string>> m_gpuTelemetryRows;
  std::uint64_t m_gpuTelemetryAuthorityGeneration{};

  friend class PlayerInfoAudioRefreshStateTestAccess;
  friend class PlayerInfoDialogBindingTestAccess;
  friend class PlayerInfoVideoRefreshStateTestAccess;
  friend class RenderManagerMediaInfoIntegrationTestAccess;
};
