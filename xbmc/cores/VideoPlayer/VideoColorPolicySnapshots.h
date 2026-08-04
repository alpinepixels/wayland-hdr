/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoAuthorityRevocation.h"
#include "VideoColorPolicy.h"

#include <compare>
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

struct VideoColorPolicySnapshotAuthorityTuple
{
  uint64_t rendererGeneration{0};
  uint64_t displayGeneration{0};
  uint64_t settingsGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return rendererGeneration != 0 && displayGeneration != 0 && settingsGeneration != 0;
  }

  auto operator<=>(const VideoColorPolicySnapshotAuthorityTuple&) const = default;
};

enum class VideoColorPolicySnapshotAuthorityState
{
  NEVER_PUBLISHED,
  CURRENT,
  REVOKED,
};

[[nodiscard]] VideoColorPolicySnapshotAuthorityTuple GetAuthorityTuple(
    const VideoColorPolicySnapshots& snapshots);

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
  [[nodiscard]] VideoAuthorityTargetResult Revoke(
      const VideoAuthorityRevocationRequest& request,
      const VideoColorPolicySnapshotAuthorityTuple& expectedCurrent);
  [[nodiscard]] std::optional<VideoColorPolicySnapshots> GetPublished() const
  {
    return m_published;
  }
  [[nodiscard]] VideoColorPolicySnapshotAuthorityState GetAuthorityState() const { return m_state; }

private:
  std::optional<VideoColorPolicySnapshots> m_published;
  std::optional<VideoColorPolicySnapshots> m_lastPublished;
  VideoColorPolicySnapshotAuthorityState m_state{
      VideoColorPolicySnapshotAuthorityState::NEVER_PUBLISHED};
};

} // namespace KODI::VIDEO
