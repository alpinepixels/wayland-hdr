/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string_view>

#if defined(KODI_VULKAN_HOST_QUALIFICATION)
#include <cstdio>
#else
#include "utils/log.h"
#endif

namespace KODI::RENDERING::VULKAN
{
// "Classic skin colours" (lookandfeel.classicskincolours). Under linear FP16 output the
// completed GUI is transformed to the appearance skins have on conventional 8-bit output:
// BT.1886 output encoding followed by the compositor's gamma-2.2 interpretation of an
// untagged surface. It changes only the completed GUI contribution; source decoding,
// reference-white scaling, presentation metadata and video are untouched.
struct VulkanGuiLegacyAppearanceParseResult
{
  bool enabled{false};
  bool valid{true};
  bool present{false};
};

[[nodiscard]] constexpr VulkanGuiLegacyAppearanceParseResult ParseVulkanGuiLegacyAppearance(
    const char* value) noexcept
{
  if (value == nullptr || *value == '\0')
    return {};
  const std::string_view view{value};
  if (view == "0")
    return {false, true, true};
  if (view == "1")
    return {true, true, true};
  return {false, false, true};
}

[[nodiscard]] constexpr bool ResolveVulkanGuiLegacyAppearanceActivation(
    bool requested, bool hasGuiInput, bool linearFp16Output) noexcept
{
  return requested && hasGuiInput && linearFp16Output;
}

// The environment variable overrides the setting for development and flights.
// Absent or invalid values leave the setting in charge.
[[nodiscard]] constexpr bool ResolveVulkanGuiLegacyAppearancePreference(
    const VulkanGuiLegacyAppearanceParseResult& environment, bool setting) noexcept
{
  return environment.present && environment.valid ? environment.enabled : setting;
}

namespace DETAIL
{
// The user-facing default (on) lives in settings.xml and is applied when the settings
// load, before any GUI is composited. Until then, and in unit tests that never load
// settings, the transform stays off so existing pixel contracts are unchanged.
inline std::atomic<bool> g_vulkanGuiLegacyAppearanceSetting{false};

[[nodiscard]] inline const VulkanGuiLegacyAppearanceParseResult&
VulkanGuiLegacyAppearanceEnvironment() noexcept
{
  static const auto parsed = [] {
    const char* value = std::getenv("KODI_VULKAN_GUI_LEGACY_APPEARANCE");
    const auto result = ParseVulkanGuiLegacyAppearance(value);
#if defined(KODI_VULKAN_HOST_QUALIFICATION)
    if (result.present && !result.valid)
      std::fprintf(stderr,
                   "VULKAN-GUI-LEGACY-APPEARANCE override=INVALID value=%s source=setting\n",
                   value ? value : "");
    else if (result.present)
      std::fprintf(stderr, "VULKAN-GUI-LEGACY-APPEARANCE override=%d source=environment\n",
                   result.enabled ? 1 : 0);
#else
    if (result.present && !result.valid)
      CLog::Log(LOGWARNING,
                "VULKAN-GUI-LEGACY-APPEARANCE override=INVALID value={} source=setting",
                value ? value : "");
    else if (result.present)
      CLog::Log(LOGINFO, "VULKAN-GUI-LEGACY-APPEARANCE override={} source=environment",
                result.enabled ? 1 : 0);
#endif
    return result;
  }();
  return parsed;
}
} // namespace DETAIL

// Owned by the settings handler; the value applies from the next recorded composition.
inline void SetVulkanGuiLegacyAppearanceSetting(bool enabled) noexcept
{
  DETAIL::g_vulkanGuiLegacyAppearanceSetting.store(enabled, std::memory_order_relaxed);
}

// Read once per recorded composition, so one composition never mixes both appearances.
[[nodiscard]] inline bool GetVulkanGuiLegacyAppearance() noexcept
{
  return ResolveVulkanGuiLegacyAppearancePreference(
      DETAIL::VulkanGuiLegacyAppearanceEnvironment(),
      DETAIL::g_vulkanGuiLegacyAppearanceSetting.load(std::memory_order_relaxed));
}

inline constexpr float VULKAN_GUI_LEGACY_BT1886_A = 0.870310545F;
inline constexpr float VULKAN_GUI_LEGACY_BT1886_B = 0.0595848374F;
inline constexpr float VULKAN_GUI_LEGACY_BT1886_GAMMA = 2.4F;
inline constexpr float VULKAN_GUI_LEGACY_KWIN_GAMMA = 2.2F;

// Normalized conventional appearance: BT.1886 output encoding followed by the
// established untagged-surface gamma-2.2 interpretation. This is not an absolute-nits
// transform and is applied only before the existing HDR GUI white-scale mapping.
[[nodiscard]] inline float EvaluateVulkanGuiLegacyAppearanceChannel(float linear) noexcept
{
  if (!(linear > 0.0F))
    return 0.0F;
  if (linear >= 1.0F)
    return 1.0F;
  const float encoded = std::clamp(
      std::pow(linear / VULKAN_GUI_LEGACY_BT1886_A, 1.0F / VULKAN_GUI_LEGACY_BT1886_GAMMA) -
          VULKAN_GUI_LEGACY_BT1886_B,
      0.0F, 1.0F);
  return std::pow(encoded, VULKAN_GUI_LEGACY_KWIN_GAMMA);
}

// The GUI target contains completed premultiplied RGBA. Preserve coverage by transforming
// straight colour and re-premultiplying exactly once. Invalid/transparent coverage fails
// closed to a zero contribution; video is never an input to this function.
[[nodiscard]] inline std::array<float, 4> EvaluateVulkanGuiLegacyAppearancePremultiplied(
    const std::array<float, 4>& gui) noexcept
{
  const float alpha = gui[3];
  if (!(alpha > 0.0F) || alpha > 1.0F)
    return {0.0F, 0.0F, 0.0F, 0.0F};
  return {EvaluateVulkanGuiLegacyAppearanceChannel(gui[0] / alpha) * alpha,
          EvaluateVulkanGuiLegacyAppearanceChannel(gui[1] / alpha) * alpha,
          EvaluateVulkanGuiLegacyAppearanceChannel(gui[2] / alpha) * alpha, alpha};
}

inline constexpr uint32_t VULKAN_GUI_COMPOSITION_FLAG_HDR_LINEAR_BT2020 = 1U << 0U;
inline constexpr uint32_t VULKAN_GUI_COMPOSITION_FLAG_LEGACY_APPEARANCE = 1U << 1U;

[[nodiscard]] constexpr uint32_t MakeVulkanGuiCompositionFlags(
    bool hdrLinearBt2020, bool legacyAppearance) noexcept
{
  return (hdrLinearBt2020 ? VULKAN_GUI_COMPOSITION_FLAG_HDR_LINEAR_BT2020 : 0U) |
         (legacyAppearance ? VULKAN_GUI_COMPOSITION_FLAG_LEGACY_APPEARANCE : 0U);
}

enum class VulkanGuiLegacyAppearanceRoute : uint32_t
{
  SPLIT_COMPOSITION = 1U << 0U,
  FUSED_OUTPUT = 1U << 1U,
  JOINED_COMPOSITION = 1U << 2U,
  JOINED_BORDER = 1U << 3U,
};

[[nodiscard]] constexpr const char* VulkanGuiLegacyAppearanceRouteName(
    VulkanGuiLegacyAppearanceRoute route) noexcept
{
  switch (route)
  {
    case VulkanGuiLegacyAppearanceRoute::SPLIT_COMPOSITION: return "split-composition";
    case VulkanGuiLegacyAppearanceRoute::FUSED_OUTPUT: return "fused-output";
    case VulkanGuiLegacyAppearanceRoute::JOINED_COMPOSITION: return "joined-composition";
    case VulkanGuiLegacyAppearanceRoute::JOINED_BORDER: return "joined-border";
  }
  return "unknown";
}

// One line per route the first time it applies, never per frame.
inline void LogVulkanGuiLegacyAppearanceActivation(VulkanGuiLegacyAppearanceRoute route) noexcept
{
  static std::atomic<uint32_t> logged{0};
  const uint32_t bit = static_cast<uint32_t>(route);
  if ((logged.fetch_or(bit, std::memory_order_relaxed) & bit) != 0)
    return;
#if defined(KODI_VULKAN_HOST_QUALIFICATION)
  std::fprintf(stderr, "VULKAN-GUI-LEGACY-APPEARANCE status=ACTIVE route=%s\n",
               VulkanGuiLegacyAppearanceRouteName(route));
#else
  CLog::Log(LOGINFO, "VULKAN-GUI-LEGACY-APPEARANCE status=ACTIVE route={}",
            VulkanGuiLegacyAppearanceRouteName(route));
#endif
}
} // namespace KODI::RENDERING::VULKAN
