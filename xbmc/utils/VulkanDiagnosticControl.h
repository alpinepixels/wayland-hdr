/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "commons/ilog.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace KODI::UTILS
{
enum class VulkanDiagnosticCategory : unsigned int
{
  VIDEO,
  OWNERSHIP,
  COMPLETION,
  COMPOSITION,
  OUTPUT,
  PRESENTATION,
  GUI,
  COLOR,
  RUNTIME,
  SUBTITLE,
  ALWAYS,
  SPECIAL_PROBE,
};

struct VulkanDiagnosticParseResult
{
  unsigned int enabledMask{0};
  std::vector<std::string> unknownCategories;

  bool IsEnabled(VulkanDiagnosticCategory category) const noexcept
  {
    return (enabledMask & Bit(category)) != 0;
  }

  static constexpr unsigned int Bit(VulkanDiagnosticCategory category) noexcept
  {
    return 1U << static_cast<unsigned int>(category);
  }
};

class VulkanDiagnosticControl
{
public:
  static VulkanDiagnosticParseResult Parse(std::string_view value)
  {
    VulkanDiagnosticParseResult result;
    constexpr auto categories = std::array{
        std::pair{std::string_view{"video"}, VulkanDiagnosticCategory::VIDEO},
        std::pair{std::string_view{"ownership"}, VulkanDiagnosticCategory::OWNERSHIP},
        std::pair{std::string_view{"completion"}, VulkanDiagnosticCategory::COMPLETION},
        std::pair{std::string_view{"composition"}, VulkanDiagnosticCategory::COMPOSITION},
        std::pair{std::string_view{"output"}, VulkanDiagnosticCategory::OUTPUT},
        std::pair{std::string_view{"presentation"}, VulkanDiagnosticCategory::PRESENTATION},
        std::pair{std::string_view{"gui"}, VulkanDiagnosticCategory::GUI},
        std::pair{std::string_view{"color"}, VulkanDiagnosticCategory::COLOR},
        std::pair{std::string_view{"runtime"}, VulkanDiagnosticCategory::RUNTIME},
        std::pair{std::string_view{"subtitle"}, VulkanDiagnosticCategory::SUBTITLE},
    };
    constexpr unsigned int allMask =
        (1U << static_cast<unsigned int>(VulkanDiagnosticCategory::ALWAYS)) - 1U;

    while (!value.empty())
    {
      const auto comma = value.find(',');
      auto token = value.substr(0, comma);
      value = comma == std::string_view::npos ? std::string_view{} : value.substr(comma + 1);

      while (!token.empty() && IsWhitespace(token.front()))
        token.remove_prefix(1);
      while (!token.empty() && IsWhitespace(token.back()))
        token.remove_suffix(1);
      if (token.empty())
        continue;

      if (EqualsAsciiCaseInsensitive(token, "all"))
      {
        result.enabledMask |= allMask;
        continue;
      }

      const auto found = std::find_if(categories.begin(), categories.end(), [&](const auto& item)
                                      { return EqualsAsciiCaseInsensitive(token, item.first); });
      if (found != categories.end())
      {
        result.enabledMask |= VulkanDiagnosticParseResult::Bit(found->second);
        continue;
      }

      const std::string unknown{token};
      if (std::find(result.unknownCategories.begin(), result.unknownCategories.end(), unknown) ==
          result.unknownCategories.end())
        result.unknownCategories.push_back(unknown);
    }
    return result;
  }

  static bool IsEnabled(VulkanDiagnosticCategory category)
  {
    if (category == VulkanDiagnosticCategory::ALWAYS)
      return true;
    if (category == VulkanDiagnosticCategory::SPECIAL_PROBE)
      return false;
    return Configuration().IsEnabled(category);
  }

  static bool ShouldLog(int level, std::string_view message)
  {
    const auto& configuration = Configuration();
    return ShouldLog(configuration, level, message);
  }

  static bool ShouldLog(const VulkanDiagnosticParseResult& configuration,
                        int level,
                        std::string_view message)
  {
    if (level == LOGWARNING || level == LOGERROR || level == LOGFATAL)
      return true;

    if (IsAlwaysMessage(message))
      return true;

    const auto category = CategoryForMessage(message);
    if (category)
    {
      if (*category == VulkanDiagnosticCategory::ALWAYS)
        return true;
      if (*category == VulkanDiagnosticCategory::SPECIAL_PROBE)
        return false;
      return configuration.IsEnabled(*category);
    }

    // Unclassified Kodi messages retain their existing logging behaviour. Known Vulkan
    // diagnostic families are decided by their explicit category above, so a format string
    // containing a possible outcome such as REJECTED or UNAVAILABLE cannot bypass its gate.
    return true;
  }

  // Literal format strings have a fixed policy. Resolve their prefix classification
  // during compilation, while retaining the runtime configuration and severity gates.
  struct FormatPolicy
  {
    bool alwaysVisible;
    std::optional<VulkanDiagnosticCategory> category;
  };

  static constexpr FormatPolicy ClassifyFormat(std::string_view format)
  {
    return {IsAlwaysMessage(format), CategoryForMessage(format)};
  }

  static bool ShouldLog(const VulkanDiagnosticParseResult& configuration,
                        int level,
                        FormatPolicy policy)
  {
    return policy.alwaysVisible || !policy.category ||
           ShouldLogCategory(configuration, *policy.category, level);
  }

  static bool ShouldLogFormat(int level, FormatPolicy policy)
  {
    return ShouldLog(Configuration(), level, policy);
  }

  static int EffectiveLevel(const VulkanDiagnosticParseResult& configuration,
                            int level,
                            FormatPolicy policy)
  {
    return level == LOGDEBUG && policy.category &&
                   *policy.category != VulkanDiagnosticCategory::ALWAYS &&
                   *policy.category != VulkanDiagnosticCategory::SPECIAL_PROBE &&
                   configuration.IsEnabled(*policy.category)
               ? LOGINFO
               : level;
  }

  static int EffectiveLevel(int level, FormatPolicy policy)
  {
    return EffectiveLevel(Configuration(), level, policy);
  }

  static bool ShouldLogFormat(int level, std::string_view format)
  {
    return ShouldLog(level, format);
  }

  static bool ShouldLogCategory(VulkanDiagnosticCategory category, int level)
  {
    return ShouldLogCategory(Configuration(), category, level);
  }

  static bool ShouldLogCategory(const VulkanDiagnosticParseResult& configuration,
                                VulkanDiagnosticCategory category,
                                int level)
  {
    if (level == LOGWARNING || level == LOGERROR || level == LOGFATAL)
      return true;
    if (category == VulkanDiagnosticCategory::ALWAYS)
      return true;
    if (category == VulkanDiagnosticCategory::SPECIAL_PROBE)
      return false;
    return configuration.IsEnabled(category);
  }

  static int EffectiveLevel(int level) noexcept { return level; }

  static int EffectiveLevel(const VulkanDiagnosticParseResult& configuration,
                            int level,
                            std::string_view message)
  {
    if (level != LOGDEBUG)
      return level;
    const auto category = CategoryForMessage(message);
    return category && *category != VulkanDiagnosticCategory::ALWAYS &&
                   *category != VulkanDiagnosticCategory::SPECIAL_PROBE &&
                   configuration.IsEnabled(*category)
               ? LOGINFO
               : level;
  }

  static int EffectiveLevel(int level, std::string_view message)
  {
    return EffectiveLevel(Configuration(), level, message);
  }

  static int EffectiveLevel(const VulkanDiagnosticParseResult& configuration,
                            int level,
                            VulkanDiagnosticCategory category) noexcept
  {
    return level == LOGDEBUG && configuration.IsEnabled(category) ? LOGINFO : level;
  }

  static int EffectiveLevel(int level, VulkanDiagnosticCategory category)
  {
    return EffectiveLevel(Configuration(), level, category);
  }

private:
  static constexpr bool IsWhitespace(char value) noexcept
  {
    return value == ' ' || value == '\t' || value == '\n' || value == '\r';
  }

  static constexpr char LowerAscii(char value) noexcept
  {
    return value >= 'A' && value <= 'Z' ? static_cast<char>(value - 'A' + 'a') : value;
  }

  static constexpr bool EqualsAsciiCaseInsensitive(std::string_view left,
                                                   std::string_view right) noexcept
  {
    if (left.size() != right.size())
      return false;
    for (size_t i = 0; i < left.size(); ++i)
    {
      if (LowerAscii(left[i]) != LowerAscii(right[i]))
        return false;
    }
    return true;
  }

  static constexpr bool StartsWith(std::string_view value, std::string_view prefix) noexcept
  {
    return value.size() >= prefix.size() && value.substr(0, prefix.size()) == prefix;
  }

  static constexpr bool Contains(std::string_view value, std::string_view part) noexcept
  {
    return value.find(part) != std::string_view::npos;
  }

  static constexpr bool IsAlwaysMessage(std::string_view message) noexcept
  {
    return StartsWith(message, "VIDEO-LIFETIME-AUTHORITY") ||
           StartsWith(message, "VIDEOTIMELINE") || StartsWith(message, "DECODERGEN") ||
           StartsWith(message, "APPLICATION-QUIESCENCE") || StartsWith(message, "STAGE5-RUNTIME") ||
           StartsWith(message, "STAGE5-STARTUP-CONFIG") ||
           StartsWith(message, "WAYLAND-VULKAN render-system active") ||
           StartsWith(message, "WAYLAND-VULKAN core admission begin") ||
           StartsWith(message, "WAYLAND-VULKAN expected physical identity:") ||
           StartsWith(message, "WAYLAND-VULKAN output execution published ") ||
           StartsWith(message, "VULKAN-CANDIDATE-RECIPE-COMPATIBILITY") ||
           StartsWith(message, "VULKAN-VIDEO-PREPARE phase=BUNDLE_ATTACH_RESULT ") ||
           StartsWith(message, "VULKAN-VIDEO-PREPARE phase=RECIPE_RESULT ") ||
           StartsWith(message, "VULKAN-VIDEO-PREPARE phase=ATTACH_RESULT ") ||
           StartsWith(message, "VULKAN-VIDEO-ATTACH state=ACTIVE activation=TRANSACTION_REARM ");
  }

  static constexpr std::optional<VulkanDiagnosticCategory> CategoryForMessage(std::string_view message)
  {
    if (StartsWith(message, "PQ_READY_OUTPUT"))
      return VulkanDiagnosticCategory::OUTPUT;
    if (StartsWith(message, "PRESENT_RENDER state=DECISION"))
      return VulkanDiagnosticCategory::PRESENTATION;
    if (StartsWith(message, "FRAME_PRESENT_SCHEDULER"))
      return VulkanDiagnosticCategory::VIDEO;
    if (StartsWith(message, "VULKAN-HDR10-CONTAINMENT phase=CONFIGURATION"))
      return VulkanDiagnosticCategory::COLOR;
    if (StartsWith(message, "R1-T-") || StartsWith(message, "R1-OUTPUT-") ||
        StartsWith(message, "R1-CURRENT-AUTHORIZATION") ||
        StartsWith(message, "R1-NATIVE-T-PREP") || StartsWith(message, "VIDEO-GEOMETRY-"))
      return VulkanDiagnosticCategory::VIDEO;
    if (StartsWith(message, "VIDEO_GUI_COMPOSITION") ||
        StartsWith(message, "VULKAN-SDR-PENDING-COMPOSITION") ||
        StartsWith(message, "VULKAN-PQ-PENDING-GUI"))
      return VulkanDiagnosticCategory::COMPOSITION;
    if (StartsWith(message, "VULKAN-RUNTIME-EXECUTION") ||
        StartsWith(message, "VULKAN-RUNTIME-STAGING") ||
        StartsWith(message, "VULKAN-RUNTIME-STAGE-GATE") ||
        StartsWith(message, "RUNTIME-OUTPUT-CANDIDATE"))
      return VulkanDiagnosticCategory::RUNTIME;
    if (StartsWith(message, "VULKAN-VIDEO-FRAME-SOURCE-CHANGE") ||
        StartsWith(message, "VIDEO-FRAME-SOURCE-DECISION"))
      return VulkanDiagnosticCategory::VIDEO;
    if (StartsWith(message, "VULKAN-VIDEO-PREPARE phase=EXECUTOR_BIND_PUBLICATION"))
      return VulkanDiagnosticCategory::COMPOSITION;
    if (StartsWith(message, "VULKAN-FRAME-DISPATCH"))
    {
      if (Contains(message, "PRESENT"))
        return VulkanDiagnosticCategory::PRESENTATION;
      if (Contains(message, "GUI"))
        return VulkanDiagnosticCategory::GUI;
      return VulkanDiagnosticCategory::RUNTIME;
    }
    if (StartsWith(message, "VULKAN-VIDEO-COMPLETION") || StartsWith(message, "STAGE5-GPU-STAGE"))
      return VulkanDiagnosticCategory::COMPLETION;
    if (StartsWith(message, "VIDEORECOVERY reject stale frame"))
      return VulkanDiagnosticCategory::VIDEO;
    if (StartsWith(message, "VULKAN-VIDEO-SUBMIT") || StartsWith(message, "VULKAN-VIDEO-TARGET") ||
        StartsWith(message, "VULKAN-VIDEO-FRAME-BRIDGE") || StartsWith(message, "VD5-") ||
        StartsWith(message, "STAGE5-CODEC-LOOP") || StartsWith(message, "STAGE5-P7") ||
        StartsWith(message, "STANDALONE-LIBPLACEBO") || StartsWith(message, "SUBMISSION-DIAG"))
      return VulkanDiagnosticCategory::VIDEO;
    if (StartsWith(message, "VULKAN-FRAME-COORDINATOR") ||
        StartsWith(message, "VULKAN-GUI-COMPOSITION-INPUT") ||
        StartsWith(message, "VULKAN-VIDEO-COMPOSITION") || StartsWith(message, "VULKAN-VIDEO-GUI"))
      return VulkanDiagnosticCategory::COMPOSITION;
    if (StartsWith(message, "VULKAN-OUTPUT-PUBLICATION") ||
        StartsWith(message, "VULKAN-SDR-OUTPUT") ||
        StartsWith(message, "VULKAN-SDR-REALIZATION-DIAG"))
      return VulkanDiagnosticCategory::OUTPUT;
    if (StartsWith(message, "VULKAN-NATIVE-PRESENT") || StartsWith(message, "STAGE5-PRESENT") ||
        StartsWith(message, "STAGE5-PRESENTATION") || StartsWith(message, "STAGE5-CADENCE"))
      return VulkanDiagnosticCategory::PRESENTATION;
    if (StartsWith(message, "VULKAN-GUI-PIXEL-PROBE"))
      return VulkanDiagnosticCategory::SPECIAL_PROBE;
    if (StartsWith(message, "VULKAN-GUI-") || StartsWith(message, "VULKAN-GUI-OSD"))
      return VulkanDiagnosticCategory::GUI;
    if (StartsWith(message, "VULKAN-SIGNAL-ENVELOPE") ||
        StartsWith(message, "LIBPLACEBO-SOURCE-DIAG") ||
        StartsWith(message, "LIBPLACEBO-TARGET-DIAG") ||
        StartsWith(message, "LIBPLACEBO-IMAGE-QUALITY") ||
        StartsWith(message, "STAGE5-COLOR-PEAK") || StartsWith(message, "STAGE5-FEL"))
      return VulkanDiagnosticCategory::COLOR;
    if (StartsWith(message, "STAGE5-TARGET") || StartsWith(message, "FRAMEOWNER"))
      return VulkanDiagnosticCategory::OWNERSHIP;
    if (StartsWith(message, "STAGE5-RUNTIME") || StartsWith(message, "STAGE5-STARTUP-CONFIG") ||
        StartsWith(message, "WAYLAND-VULKAN") || StartsWith(message, "VULKAN-VIDEO-PREPARE") ||
        StartsWith(message, "VULKAN-VIDEO-ATTACH") || StartsWith(message, "APPLICATION-QUIESCENCE"))
      return VulkanDiagnosticCategory::RUNTIME;
    if (StartsWith(message, "VIDEO-LIFETIME-AUTHORITY") || StartsWith(message, "VIDEOTIMELINE") ||
        StartsWith(message, "DECODERGEN"))
      return VulkanDiagnosticCategory::ALWAYS;
    return std::nullopt;
  }

  static VulkanDiagnosticParseResult ParseFromEnvironment()
  {
    const char* value = std::getenv("KODI_VULKAN_DIAGNOSTICS");
    auto parsed = Parse(value ? std::string_view{value} : std::string_view{});
    if (std::getenv("KODI_STAGE5_DIAGNOSTIC_FEL_RESOURCE_IDS") != nullptr)
      parsed.enabledMask |= VulkanDiagnosticParseResult::Bit(VulkanDiagnosticCategory::COLOR);
    if (parsed.unknownCategories.empty())
      return parsed;
    std::string unknown;
    for (const auto& category : parsed.unknownCategories)
    {
      if (!unknown.empty())
        unknown += ',';
      unknown += category;
    }
    CLog::Log(LOGWARNING, "KODI_VULKAN_DIAGNOSTICS ignored unknown categories: {}", unknown);
    return parsed;
  }

  static const VulkanDiagnosticParseResult& Configuration()
  {
    static const auto config = ParseFromEnvironment();
    return config;
  }
};
} // namespace KODI::UTILS

#define KODI_VULKAN_DIAGNOSTIC_LOG(level, ...) KODI_VULKAN_DIAGNOSTIC_LOG_IMPL(level, __VA_ARGS__)
#define KODI_VULKAN_DIAGNOSTIC_LOG_IMPL(level, format, ...) \
  do \
  { \
    constexpr auto kodiDiagnosticFormatPolicy = \
        ::KODI::UTILS::VulkanDiagnosticControl::ClassifyFormat((format)); \
    if (::KODI::UTILS::VulkanDiagnosticControl::ShouldLogFormat((level), kodiDiagnosticFormatPolicy)) \
      CLog::Log(::KODI::UTILS::VulkanDiagnosticControl::EffectiveLevel((level), kodiDiagnosticFormatPolicy), \
                (format)__VA_OPT__(, ) __VA_ARGS__); \
  } while (false)
#define KODI_VULKAN_DIAGNOSTIC_LOG_CATEGORY(category, level, format, ...) \
  do \
  { \
    if (::KODI::UTILS::VulkanDiagnosticControl::ShouldLogCategory((category), (level))) \
      CLog::Log(::KODI::UTILS::VulkanDiagnosticControl::EffectiveLevel((level), (category)), \
                (format)__VA_OPT__(, ) __VA_ARGS__); \
  } while (false)
#define KODI_VULKAN_DIAGNOSTIC_LOGF(level, format, ...) \
  do \
  { \
    constexpr auto kodiDiagnosticFormatPolicy = \
        ::KODI::UTILS::VulkanDiagnosticControl::ClassifyFormat((format)); \
    if (::KODI::UTILS::VulkanDiagnosticControl::ShouldLogFormat((level), kodiDiagnosticFormatPolicy)) \
      CLog::LogF(::KODI::UTILS::VulkanDiagnosticControl::EffectiveLevel((level), kodiDiagnosticFormatPolicy), \
                 format __VA_OPT__(, ) __VA_ARGS__); \
  } while (false)
