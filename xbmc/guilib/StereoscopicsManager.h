/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * @file StereoscopicsManager.cpp
 * @brief This class acts as container for stereoscopic related functions
 */

#include "guilib/IMsgTargetCallback.h"
#include "cores/IPlayerCallback.h"
#include "rendering/RenderSystemTypes.h"
#include "settings/lib/ISettingCallback.h"

#include <memory>
#include <optional>
#include <stdlib.h>

namespace KODI::GUILIB
{
// Do not keep a player alive across a nested GUI loop. Native replacement can
// also reuse the same player object, so its request identity is required.
struct StereoPlaybackIdentity
{
  PlaybackRequestIdentity request;
  std::weak_ptr<const void> player;

  [[nodiscard]] bool Matches(const StereoPlaybackIdentity& other) const
  {
    return request == other.request && !player.owner_before(other.player) &&
           !other.player.owner_before(player);
  }
};

// Owner-only admission for stereo work. Native requests must have delivered
// AVSTARTED (stream sync complete); AVCHANGE alone cannot admit a dialog.
class StereoStreamChangeAdmission
{
public:
  void Observe(const StereoPlaybackIdentity& identity, bool streamsReady)
  {
    if (streamsReady)
      m_ready = identity;
    m_pending = identity;
  }

  template<typename Current>
  std::optional<StereoPlaybackIdentity> TakeReady(Current current)
  {
    if (!m_pending)
      return std::nullopt;
    if (!current(*m_pending))
    {
      m_pending.reset();
      return std::nullopt;
    }
    if (m_pending->request && (!m_ready || !m_ready->Matches(*m_pending)))
      return std::nullopt;
    auto result = m_pending;
    m_pending.reset();
    return result;
  }

  void Reset()
  {
    m_pending.reset();
    m_ready.reset();
  }

private:
  std::optional<StereoPlaybackIdentity> m_pending;
  std::optional<StereoPlaybackIdentity> m_ready;
};

// All operations run on the GUI owner. A modal choice may dispatch stop or
// replacement recursively. Revalidate after each potentially reentrant step.
template<typename Current, typename Pause, typename Choose, typename Apply, typename Resume>
void RunStereoPlaybackInteraction(Current current,
                                  Pause pause,
                                  Choose choose,
                                  Apply apply,
                                  Resume resume)
{
  if (!current())
    return;

  const bool pausedByInteraction = pause();
  if (!current())
    return;

  const auto choice = choose();
  if (!current())
    return;

  if (choice)
    apply(*choice);

  if (pausedByInteraction && current())
    resume();
}
} // namespace KODI::GUILIB

class CAction;
class CDataCacheCore;
class CGUIWindowManager;
class CSettings;

enum STEREOSCOPIC_PLAYBACK_MODE
{
  STEREOSCOPIC_PLAYBACK_MODE_ASK,
  STEREOSCOPIC_PLAYBACK_MODE_PREFERRED,
  STEREOSCOPIC_PLAYBACK_MODE_MONO,

  STEREOSCOPIC_PLAYBACK_MODE_IGNORE = 100,
};

class CStereoscopicsManager : public ISettingCallback,
                              public IMsgTargetCallback
{
public:
  CStereoscopicsManager();

  ~CStereoscopicsManager(void) override;

  void Initialize();

  RenderStereoMode GetStereoMode(void) const;
  std::string DetectStereoModeByString(const std::string& needle) const;
  std::string GetLabelForStereoMode(const RenderStereoMode mode) const;

  void SetStereoMode(const RenderStereoMode mode);

  static const char* ConvertGuiStereoModeToString(const RenderStereoMode mode);
  /**
   * @brief Converts a stereoscopics related action/command from Builtins and JsonRPC into the according cAction ID.
   * @param command The command/action
   * @param parameter The parameter of the command
   * @return The integer of the according cAction or -1 if not valid
   */
  static CAction ConvertActionCommandToAction(const std::string &command, const std::string &parameter);
  static std::string NormalizeStereoMode(const std::string &mode);

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  bool OnMessage(CGUIMessage &message) override;
  // Service only after the owner's message dispatch returns.
  void ProcessPendingStreamChange();
  /*!
   * @brief Handle 3D specific cActions
   * @param action The action to process
   * @return True if action could be handled, false otherwise.
   */
  bool OnAction(const CAction &action);

private:
  void QueueStreamChange(const PlaybackRequestIdentity& request, bool streamsReady);
  void ProcessStreamChange(const KODI::GUILIB::StereoPlaybackIdentity& identity);
  bool IsStreamChangeCurrent(const KODI::GUILIB::StereoPlaybackIdentity& identity) const;

  RenderStereoMode GetNextSupportedStereoMode(const RenderStereoMode currentMode,
                                              int step = 1) const;
  RenderStereoMode GetStereoModeByUserChoice() const;
  RenderStereoMode GetStereoModeOfPlayingVideo(void) const;
  RenderStereoMode GetPreferredPlaybackMode(void) const;
  std::string GetVideoStereoMode() const;
  bool IsVideoStereoscopic() const;

  void SetStereoModeByUser(const RenderStereoMode mode);

  void ApplyStereoMode(const RenderStereoMode mode, bool notify = true);
  void OnPlaybackStopped(void);

  /**
   * @brief will convert a string representation into a GUI stereo mode
   * @param mode The string to convert
   * @return RenderStereoMode::UNDEFINED if not found, otherwise the according int of the RenderStereoMode enum
   */
  static RenderStereoMode ConvertStringToGuiStereoMode(const std::string& mode);
  static RenderStereoMode ConvertVideoToGuiStereoMode(const std::string& mode);

  // Construction parameters
  std::shared_ptr<CSettings> m_settings;

  // Stereoscopic parameters
  RenderStereoMode m_stereoModeSetByUser;
  RenderStereoMode m_lastStereoModeSetByUser;

  // Owner-only state: a nested modal loop can deliver another AV change.
  std::optional<KODI::GUILIB::StereoPlaybackIdentity> m_activeStreamChange;
  KODI::GUILIB::StereoStreamChangeAdmission m_streamChangeAdmission;
};
