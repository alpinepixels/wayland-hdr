/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"

#include <cstdint>
#include <optional>

namespace KODI::RENDERING::VULKAN
{

enum class VulkanNativeOutputPolicyOwner
{
  SYSTEM_NEUTRAL,
};

//! Immutable provenance for one application-lifetime output-policy selection.
//! This authorizes recipe policy only; it does not activate or realize an output.
struct VulkanNativeOutputPolicySnapshot
{
  VulkanNativeOutputPolicyOwner owner{VulkanNativeOutputPolicyOwner::SYSTEM_NEUTRAL};
  uint64_t authorityIdentity{};
  uint64_t generation{};
  KODI::VIDEO::OutputSurfaceEncoding encoding{KODI::VIDEO::OutputSurfaceEncoding::SDR};
  KODI::VIDEO::OutputColorPrimaries outputPrimaries{KODI::VIDEO::OutputColorPrimaries::BT709};

  [[nodiscard]] bool IsValid() const noexcept;
  [[nodiscard]] std::optional<KODI::VIDEO::OutputRealizationIntent> MakeRealizationIntent(
      std::optional<float> referenceWhiteNits = std::nullopt) const noexcept;
  friend bool operator==(const VulkanNativeOutputPolicySnapshot&,
                         const VulkanNativeOutputPolicySnapshot&) = default;
};

enum class VulkanNativeOutputPolicyRequestStatus
{
  ACCEPTED,
  UNCHANGED,
  UNSUPPORTED_POLICY,
  GENERATION_EXHAUSTED,
  AUTHORITY_UNAVAILABLE,
};

struct VulkanNativeOutputPolicyRequestResult
{
  VulkanNativeOutputPolicyRequestStatus status{
      VulkanNativeOutputPolicyRequestStatus::AUTHORITY_UNAVAILABLE};
  VulkanNativeOutputPolicySnapshot snapshot;

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanNativeOutputPolicyRequestStatus::ACCEPTED ||
           status == VulkanNativeOutputPolicyRequestStatus::UNCHANGED;
  }
};

//! Narrow system-neutral policy requester. It carries selection into a runtime recipe but owns
//! no physical-output activation, realization, presentation, or retirement authority.
class VulkanNativeOutputPolicyAuthority final
{
public:
  VulkanNativeOutputPolicyAuthority() noexcept;
  VulkanNativeOutputPolicyAuthority(const VulkanNativeOutputPolicyAuthority&) = delete;
  VulkanNativeOutputPolicyAuthority& operator=(const VulkanNativeOutputPolicyAuthority&) = delete;
  VulkanNativeOutputPolicyAuthority(VulkanNativeOutputPolicyAuthority&&) = delete;
  VulkanNativeOutputPolicyAuthority& operator=(VulkanNativeOutputPolicyAuthority&&) = delete;

  [[nodiscard]] VulkanNativeOutputPolicySnapshot Current() const noexcept;
  [[nodiscard]] VulkanNativeOutputPolicyRequestResult RequestSystemNeutral(
      KODI::VIDEO::OutputSurfaceEncoding encoding,
      KODI::VIDEO::OutputColorPrimaries outputPrimaries) noexcept;
  [[nodiscard]] bool IsCurrent(const VulkanNativeOutputPolicySnapshot& snapshot) const noexcept;

private:
  uint64_t m_authorityIdentity{};
  uint64_t m_generation{1};
  KODI::VIDEO::OutputSurfaceEncoding m_encoding{KODI::VIDEO::OutputSurfaceEncoding::SDR};
  KODI::VIDEO::OutputColorPrimaries m_outputPrimaries{KODI::VIDEO::OutputColorPrimaries::BT709};
};

} // namespace KODI::RENDERING::VULKAN
