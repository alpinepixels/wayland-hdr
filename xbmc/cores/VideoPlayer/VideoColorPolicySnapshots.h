/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoColorPolicy.h"

#include <cstdint>
#include <optional>
#include <string>

class CHDRCapabilities;

namespace KODI::VIDEO
{

inline constexpr float CONSERVATIVE_PLATFORM_HDR10_PEAK_LUMINANCE_NITS = 1000.0F;

struct VideoColorPolicySnapshots
{
  RendererColorCapabilities renderer;
  DisplayColorCapabilities display;
  VideoColorPolicySettings settings;

  [[nodiscard]] bool HasValidGenerations() const;
};

[[nodiscard]] bool HasSameRendererColorCapabilities(const RendererColorCapabilities& left,
                                                    const RendererColorCapabilities& right);
[[nodiscard]] bool HasSameDisplayColorCapabilities(const DisplayColorCapabilities& left,
                                                   const DisplayColorCapabilities& right);
[[nodiscard]] bool HasSameVideoColorPolicySettings(const VideoColorPolicySettings& left,
                                                   const VideoColorPolicySettings& right);
[[nodiscard]] VideoColorPolicySettings NormalizeVideoColorPolicySettings(
    VideoColorPolicySettings settings);
[[nodiscard]] DisplayColorCapabilities MakeConservativeDisplayColorCapabilities(
    const CHDRCapabilities& capabilities, bool hdrEnabled);
[[nodiscard]] bool IsHdrPolicyOutputEnabled(const CHDRCapabilities& capabilities,
                                            bool outputActive,
                                            bool settingEnabled);
[[nodiscard]] uint64_t NextSemanticGeneration(uint64_t current);
[[nodiscard]] std::string ToString(const VideoColorPolicySnapshots& snapshots);

class VideoColorPolicySnapshotOwner
{
public:
  [[nodiscard]] VideoColorPolicySnapshots Publish(VideoColorPolicySnapshots candidate);
  [[nodiscard]] std::optional<VideoColorPolicySnapshots> GetPublished() const
  {
    return m_published;
  }

private:
  std::optional<VideoColorPolicySnapshots> m_published;
};

} // namespace KODI::VIDEO
