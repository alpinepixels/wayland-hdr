/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "VideoAuthorityRevocation.h"
#include "VideoColorPolicy.h"

#include <compare>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace KODI::VIDEO
{

inline constexpr float CONSERVATIVE_PLATFORM_HDR10_PEAK_LUMINANCE_NITS = 1000.0F;

struct VideoColorPolicySnapshots
{
  RendererColorCapabilities renderer;
  DisplayColorCapabilities display;
  VideoColorPolicySettings settings;
  // False identifies legacy/test policy construction that did not sample the
  // canonical output environment. Modern RenderManager construction sets this
  // before publishing; absence must not be confused with an UNKNOWN query.
  bool hasOutputEnvironment{false};
  OutputEnvironmentSnapshot outputEnvironment;

  VideoColorPolicySnapshots() = default;
  VideoColorPolicySnapshots(RendererColorCapabilities rendererCapabilities,
                            DisplayColorCapabilities displayCapabilities,
                            VideoColorPolicySettings policySettings,
                            OutputEnvironmentSnapshot environment = {},
                            bool hasEnvironment = false)
    : renderer(std::move(rendererCapabilities)),
      display(std::move(displayCapabilities)),
      settings(std::move(policySettings)),
      hasOutputEnvironment(hasEnvironment),
      outputEnvironment(std::move(environment))
  {
  }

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
//! Compares the preferences that select the output policy: route, output encoding, tone mapping,
//! peak detection. The settings generation advances only when these change, so a change here
//! requalifies the committed output.
[[nodiscard]] bool HasSameVideoColorPolicySettings(const VideoColorPolicySettings& left,
                                                    const VideoColorPolicySettings& right);
//! Compares the per-picture processing preferences (scaler preset, brightness, contrast). They
//! change how the renderer processes each picture but not the output contract, so they do not
//! advance the settings generation: the published snapshot carries them, and every picture
//! resolves its policy from it.
[[nodiscard]] bool HasSameVideoProcessingPreferences(const VideoColorPolicySettings& left,
                                                      const VideoColorPolicySettings& right);
[[nodiscard]] bool HasSameOutputEnvironmentSnapshot(const OutputEnvironmentSnapshot& left,
                                                     const OutputEnvironmentSnapshot& right);
//! Validate independent policy and environment identities against one publication.
[[nodiscard]] inline bool MatchesPolicyAndOutputEnvironment(
    const VideoColorPolicySnapshots& published,
    const VideoColorPolicySnapshotAuthorityTuple& policy,
    const OutputEnvironmentSnapshot& environment)
{
  return published.HasValidGenerations() && published.hasOutputEnvironment &&
         policy.IsValid() && GetAuthorityTuple(published) == policy &&
         environment.Identity().IsValid() &&
         published.outputEnvironment.Identity() == environment.Identity() &&
         HasSameOutputEnvironmentSnapshot(published.outputEnvironment, environment);
}

[[nodiscard]] bool HasSameOutputEnvironmentDisplayFacts(const OutputEnvironmentSnapshot& left,
                                                         const OutputEnvironmentSnapshot& right);
[[nodiscard]] bool HasSameOutputEnvironmentPolicyFacts(const OutputEnvironmentSnapshot& left,
                                                        const OutputEnvironmentSnapshot& right);
[[nodiscard]] VideoColorPolicySettings NormalizeVideoColorPolicySettings(
    VideoColorPolicySettings settings);
[[nodiscard]] DisplayColorCapabilities MakeConservativeDisplayColorCapabilities(
    const DisplayCapabilityQuery& query, bool hdrOutputRouteEnabled);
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
  // Revocation ends presentation-qualified policy authority, but the last
  // immutable display/settings snapshot remains evidence for a later
  // system-neutral output transition. Idle SDR restoration must not invent a
  // video frame merely to recover these facts.
  [[nodiscard]] std::optional<VideoColorPolicySnapshots> GetLastPublished() const
  {
    return m_lastPublished;
  }
  [[nodiscard]] VideoColorPolicySnapshotAuthorityState GetAuthorityState() const { return m_state; }

private:
  std::optional<VideoColorPolicySnapshots> m_published;
  std::optional<VideoColorPolicySnapshots> m_lastPublished;
  // Monotonic even across snapshots without an environment and authority
  // revocation, so an old environment identity is never reused.
  uint64_t m_outputEnvironmentSettingsGeneration{0};
  VideoColorPolicySnapshotAuthorityState m_state{
      VideoColorPolicySnapshotAuthorityState::NEVER_PUBLISHED};
};

// Application-lifetime authority for the immutable color-policy history.
// RenderManager is a participant in this authority, not its owner.
class VideoColorPolicyAuthority final
{
public:
  [[nodiscard]] VideoColorPolicySnapshots Publish(VideoColorPolicySnapshots candidate);
  [[nodiscard]] VideoAuthorityTargetResult Revoke(
      const VideoAuthorityRevocationRequest& request,
      const VideoColorPolicySnapshotAuthorityTuple& expectedCurrent);
  [[nodiscard]] std::optional<VideoColorPolicySnapshots> GetPublished() const;
  [[nodiscard]] std::optional<VideoColorPolicySnapshots> GetLastPublished() const;
  [[nodiscard]] VideoColorPolicySnapshotAuthorityState GetAuthorityState() const;

private:
  mutable std::mutex m_mutex;
  VideoColorPolicySnapshotOwner m_owner;
};

} // namespace KODI::VIDEO
