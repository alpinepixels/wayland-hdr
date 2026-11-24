/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/VideoPlayer/Process/ProcessInfo.h"
#include "cores/VideoPlayer/VideoSelectionPolicy.h"

#include <functional>
#include <map>
#include <string>
#include <vector>

extern "C" {
#include <libavutil/pixfmt.h>
}

class CDVDVideoCodec;
class CDVDAudioCodec;
class CDVDOverlayCodec;
class IHardwareDecoder;

class CDemuxStreamVideo;
class CDVDStreamInfo;
class CDVDCodecOption;
class CDVDCodecOptions;
class CWinSystemBase;

enum class VideoCodecCreationUse
{
  INSPECTION,
  PLAYBACK,
};

enum class VideoCodecFactoryRoute
{
  EXISTING_PLATFORM_ROUTE,
  INTEGRATED_WAYLAND,
  ACTIVE_WINDOW_SYSTEM_UNAVAILABLE,
};

//! Route from the actual active window-system owner, not the requested/saved renderer preference.
[[nodiscard]] VideoCodecFactoryRoute ResolveVideoCodecFactoryRoute(
    VideoCodecCreationUse use, CWinSystemBase* activeWindowSystem);

//! Validate that the committed Wayland session still names the active window system/backend.
[[nodiscard]] bool IsGraphicsSessionConsistentWithWindowSystem(
    CWinSystemBase& activeWindowSystem,
    const KODI::RENDERING::GraphicsSessionIdentity& session);

struct PlaybackDecoderFactoryPlan
{
  bool accepted{false};
  bool sessionValid{false};
  RenderBackend renderer{RenderBackend::UNKNOWN};
  StartupDecodeOverride requested{StartupDecodeOverride::AUTO};
  StartupDecodeOverride effective{StartupDecodeOverride::AUTO};
  KODI::VIDEO::SELECTION::PreferenceSource preferenceSource{
      KODI::VIDEO::SELECTION::PreferenceSource::DEFAULT};
  KODI::VIDEO::SELECTION::RejectionReason rejection{
      KODI::VIDEO::SELECTION::RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED};
  std::optional<KODI::RENDERING::GraphicsSessionIdentity> graphicsSession;
  std::vector<StartupDecodeOverride> orderedBackends;
};

//! The integrated priority model is restricted to the committed Linux Wayland renderer session.
[[nodiscard]] bool IsIntegratedWaylandPlaybackSession(
    const KODI::RENDERING::GraphicsSessionIdentity& session) noexcept;

[[nodiscard]] PlaybackDecoderFactoryPlan ResolvePlaybackDecoderFactoryPlan(
    const KODI::RENDERING::CGraphicsSessionAuthority* graphicsAuthority,
    StartupDecodeOverride requested,
    bool commandLineOverridePresent,
    bool codecRequiresSoftware,
    KODI::VIDEO::SELECTION::PreferenceSource preferenceSource =
        KODI::VIDEO::SELECTION::PreferenceSource::DEFAULT);

using CreateHWVideoCodec =
    std::function<std::unique_ptr<CDVDVideoCodec>(CProcessInfo& processInfo)>;
using CreateHWAccel = std::function<IHardwareDecoder*(
    CDVDStreamInfo& hint, CProcessInfo& processInfo, AVPixelFormat fmt)>;
using CreateHWAudioCodec =
    std::function<std::unique_ptr<CDVDAudioCodec>(CProcessInfo& processInfo)>;

class CDVDFactoryCodec
{
public:
  static std::unique_ptr<CDVDVideoCodec> CreateVideoCodec(CDVDStreamInfo& hint,
                                                          CProcessInfo& processInfo,
                                                          VideoCodecCreationUse use =
                                                              VideoCodecCreationUse::INSPECTION);

  static IHardwareDecoder* CreateVideoCodecHWAccel(const std::string& id,
                                                   CDVDStreamInfo& hint,
                                                   CProcessInfo& processInfo,
                                                   AVPixelFormat fmt);

  static std::unique_ptr<CDVDAudioCodec> CreateAudioCodec(CDVDStreamInfo& hint,
                                                          CProcessInfo& processInfo,
                                                          bool allowpassthrough,
                                                          bool allowdtshddecode,
                                                          CAEStreamInfo::DataType ptStreamType);

  static std::unique_ptr<CDVDOverlayCodec> CreateOverlayCodec(CDVDStreamInfo& hint);

  static void RegisterHWVideoCodec(const std::string& id, CreateHWVideoCodec createFunc);
  static void ClearHWVideoCodecs();

  static void RegisterHWAccel(const std::string& id, CreateHWAccel createFunc);
  static std::vector<std::string> GetHWAccels();
  static void ClearHWAccels();

  static void RegisterHWAudioCodec(const std::string& id, CreateHWAudioCodec createFunc);
  static void ClearHWAudioCodecs();


protected:
  static std::unique_ptr<CDVDVideoCodec> CreateVideoCodecHW(const std::string& id,
                                                            CProcessInfo& processInfo);
  static std::unique_ptr<CDVDAudioCodec> CreateAudioCodecHW(const std::string& id,
                                                            CProcessInfo& processInfo);

  static std::map<std::string, CreateHWVideoCodec> m_hwVideoCodecs;
  static std::map<std::string, CreateHWAccel> m_hwAccels;
  static std::map<std::string, CreateHWAudioCodec> m_hwAudioCodecs;
};

