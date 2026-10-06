/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::WINDOWING
{

enum class RuntimeOutputDomain
{
  SDR,
  HDR,
};

enum class RuntimeOutputParticipants
{
  GUI_ONLY,
  VIDEO_GUI,
};

enum class RuntimeContentRequirement
{
  NONE,
  SDR,
  HDR,
};

//! Whether the selected presentation backend has an authoritative qualified GUI PQ route.
//! UNKNOWN is temporary absence of capability facts, not a negative capability.
enum class HDRGuiOutputCapability
{
  UNKNOWN,
  SUPPORTED,
  UNSUPPORTED,
};

//! Immutable application-level output intent. It describes a desired domain and participants,
//! not a native recipe, physical target, or transition state.
struct RuntimeOutputRequest
{
  uint64_t generation{};
  RuntimeOutputDomain domain{RuntimeOutputDomain::SDR};
  RuntimeOutputParticipants participants{RuntimeOutputParticipants::GUI_ONLY};

  [[nodiscard]] bool IsValid() const noexcept { return generation != 0; }
  friend bool operator==(const RuntimeOutputRequest&, const RuntimeOutputRequest&) = default;
};

//! Qualified content-policy input handed from the video producer to the application/window
//! owner. It carries source and renderer generations only to reject stale publication; it grants
//! no video, runtime, or presentation authority.
struct RuntimeContentRequirementPublication
{
  RuntimeContentRequirement requirement{RuntimeContentRequirement::NONE};
  uint64_t publicationGeneration{};
  uint32_t sourceEpoch{};
  uint64_t sourceSequence{};
  uint64_t timelineGeneration{};
  uint64_t rendererLifecycleGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t rendererPolicyGeneration{};
  uint64_t displayPolicyGeneration{};
  uint64_t settingsPolicyGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return (requirement == RuntimeContentRequirement::SDR ||
            requirement == RuntimeContentRequirement::HDR) &&
           publicationGeneration != 0 && sourceEpoch != 0 && sourceSequence != 0 &&
           timelineGeneration != 0 && rendererLifecycleGeneration != 0 &&
           rendererExecutionGeneration != 0 && rendererPolicyGeneration != 0 &&
           displayPolicyGeneration != 0 && settingsPolicyGeneration != 0;
  }

  friend bool operator==(const RuntimeContentRequirementPublication&,
                         const RuntimeContentRequirementPublication&) = default;
};

} // namespace KODI::WINDOWING
