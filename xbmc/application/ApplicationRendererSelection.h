/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "application/AppParams.h"
#include "cores/VideoPlayer/VideoSelectionPolicy.h"
#include "rendering/GraphicsSessionAuthority.h"
#include "rendering/RenderSystemTypes.h"

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

struct RendererWindowSystemSelection
{
  std::optional<std::string> windowing;
  std::string error;
};

enum class RendererBackendValidation
{
  NOT_FORCED,
  VALIDATION_DEFERRED,
  ACCEPTED,
  BACKEND_TYPE_MISMATCH,
  IDENTITY_UNAVAILABLE,
};

enum class RendererBackendIdentityPhase
{
  BEFORE_WINDOW_INIT,
  WINDOW_SYSTEM_INITIALIZED,
  RENDER_SYSTEM_INITIALIZED,
};

inline RendererBackendValidation ValidateRendererBackend(StartupRendererOverride requested,
                                                         RenderBackend actual,
                                                         RendererBackendIdentityPhase phase)
{
  if (requested == StartupRendererOverride::AUTO)
    return RendererBackendValidation::NOT_FORCED;

  if (actual == RenderBackend::UNKNOWN)
    return phase == RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED
               ? RendererBackendValidation::IDENTITY_UNAVAILABLE
               : RendererBackendValidation::VALIDATION_DEFERRED;

  const RenderBackend expected =
      requested == StartupRendererOverride::VULKAN ? RenderBackend::VULKAN : RenderBackend::OPENGL;
  return actual == expected ? RendererBackendValidation::ACCEPTED
                            : RendererBackendValidation::BACKEND_TYPE_MISMATCH;
}

inline RendererWindowSystemSelection ResolveRendererWindowSystem(
    StartupRendererOverride renderer,
    const std::vector<std::string>& available,
    std::string_view explicitWindowing)
{
  if (renderer == StartupRendererOverride::AUTO)
  {
    if (explicitWindowing.empty())
      return {};
    for (const auto& name : available)
      if (name == explicitWindowing)
        return {name, {}};
    return {{}, "explicit windowing system is unavailable"};
  }

  const bool wantVulkan = renderer == StartupRendererOverride::VULKAN;
  const auto matches = [wantVulkan](const std::string& name)
  { return (name.find("vulkan") != std::string::npos) == wantVulkan; };
  for (const auto& name : available)
  {
    if (name == explicitWindowing && !explicitWindowing.empty())
      return matches(name)
                 ? RendererWindowSystemSelection{name, {}}
                 : RendererWindowSystemSelection{{}, "renderer conflicts with --windowing"};
  }
  if (!explicitWindowing.empty())
    return {{}, "explicit windowing system is unavailable"};
  for (const auto& name : available)
    if (matches(name))
      return {name, {}};
  return {{},
          wantVulkan ? "native Vulkan windowing system is unavailable"
                     : "OpenGL windowing system is unavailable"};
}

enum class StartupWindowSystemRoute
{
  WAYLAND,
  X11,
  GBM,
  UNKNOWN,
};

enum class StartupWindowSystemRejection
{
  NONE,
  FACTORY_UNAVAILABLE,
  SESSION_INCOMPATIBLE,
  UNSUPPORTED_WINDOW_SYSTEM,
  NO_SUITABLE_WINDOW_SYSTEM,
};

struct StartupWindowSystemEnvironment
{
  bool waylandDisplayAvailable{false};
  bool x11DisplayAvailable{false};
};

struct StartupWindowSystemResolution
{
  StartupWindowSystemRoute route{StartupWindowSystemRoute::UNKNOWN};
  StartupWindowSystemRejection rejection{StartupWindowSystemRejection::NONE};
  std::vector<std::string> eligibleWindowSystems;

  [[nodiscard]] bool IsUsable() const noexcept
  {
    return rejection == StartupWindowSystemRejection::NONE && !eligibleWindowSystems.empty();
  }
};

inline StartupWindowSystemRoute GetStartupWindowSystemRoute(std::string_view name) noexcept
{
  if (name == "wayland" || name == "wayland-vulkan")
    return StartupWindowSystemRoute::WAYLAND;
  if (name == "x11")
    return StartupWindowSystemRoute::X11;
  if (name == "gbm")
    return StartupWindowSystemRoute::GBM;
  return StartupWindowSystemRoute::UNKNOWN;
}

//! Resolve platform-appropriate window-system candidates independently of factory order.
//! Wayland wins over an accompanying XWayland DISPLAY. An explicit windowing request selects
//! only that route, and GBM is eligible only when neither window manager is present.
inline StartupWindowSystemResolution ResolveStartupWindowSystems(
    const std::vector<std::string>& available,
    StartupWindowSystemEnvironment environment,
    std::string_view explicitWindowing)
{
  StartupWindowSystemResolution result;
  const auto isRegistered = [&available](std::string_view name)
  { return std::find(available.begin(), available.end(), name) != available.end(); };
  const auto isEnvironmentEligible = [environment](StartupWindowSystemRoute route)
  {
    switch (route)
    {
      case StartupWindowSystemRoute::WAYLAND:
        return environment.waylandDisplayAvailable;
      case StartupWindowSystemRoute::X11:
        return environment.x11DisplayAvailable;
      case StartupWindowSystemRoute::GBM:
        return !environment.waylandDisplayAvailable && !environment.x11DisplayAvailable;
      case StartupWindowSystemRoute::UNKNOWN:
        return false;
    }
    return false;
  };

  if (!explicitWindowing.empty())
  {
    result.route = GetStartupWindowSystemRoute(explicitWindowing);
    if (result.route == StartupWindowSystemRoute::UNKNOWN)
    {
      result.rejection = StartupWindowSystemRejection::UNSUPPORTED_WINDOW_SYSTEM;
      return result;
    }
    if (!isRegistered(explicitWindowing))
    {
      result.rejection = StartupWindowSystemRejection::FACTORY_UNAVAILABLE;
      return result;
    }
    if (!isEnvironmentEligible(result.route))
    {
      result.rejection = StartupWindowSystemRejection::SESSION_INCOMPATIBLE;
      return result;
    }
    result.eligibleWindowSystems.emplace_back(explicitWindowing);
    return result;
  }

  if (environment.waylandDisplayAvailable)
    result.route = StartupWindowSystemRoute::WAYLAND;
  else if (environment.x11DisplayAvailable)
    result.route = StartupWindowSystemRoute::X11;
  else
    result.route = StartupWindowSystemRoute::GBM;

  for (const auto& name : available)
    if (GetStartupWindowSystemRoute(name) == result.route)
      result.eligibleWindowSystems.push_back(name);
  std::sort(result.eligibleWindowSystems.begin(), result.eligibleWindowSystems.end());
  result.eligibleWindowSystems.erase(
      std::unique(result.eligibleWindowSystems.begin(), result.eligibleWindowSystems.end()),
      result.eligibleWindowSystems.end());
  if (result.eligibleWindowSystems.empty())
    result.rejection = StartupWindowSystemRejection::NO_SUITABLE_WINDOW_SYSTEM;
  return result;
}

struct RendererStartupCandidate
{
  std::string windowingSystem;
  RenderBackend backend{RenderBackend::UNKNOWN};
};

struct RendererStartupProbeResult
{
  KODI::VIDEO::SELECTION::CapabilityState state{KODI::VIDEO::SELECTION::CapabilityState::UNKNOWN};
  bool needsRetirement{false};
  bool terminalFailure{false};
};

enum class RendererStartupExecutionStatus
{
  SELECTED,
  UNSATISFIED,
  RETIREMENT_FAILED,
  TERMINAL_FAILURE,
};

struct RendererStartupExecutionResult
{
  RendererStartupExecutionStatus status{RendererStartupExecutionStatus::UNSATISFIED};
  std::optional<RenderBackend> activeBackend;
  std::string activeWindowingSystem;
  KODI::VIDEO::SELECTION::RendererSelectionResult selection;
  std::vector<std::string> attemptedWindowSystems;
};

enum class GraphicsSessionStartupCommitStatus
{
  COMMITTED,
  STARTUP_NOT_COMMITTED,
  BACKEND_IDENTITY_MISMATCH,
  WINDOW_SYSTEM_IDENTITY_MISMATCH,
  AUTHORITY_REJECTED,
};

//! Publish the actual graphics session only after C2's fully qualified candidate was selected.
inline GraphicsSessionStartupCommitStatus CommitGraphicsSessionFromStartup(
    KODI::RENDERING::CGraphicsSessionAuthority& authority,
    const RendererStartupExecutionResult& startup,
    RenderBackend actualBackend,
    std::string_view actualFactoryName,
    std::string actualWindowSystemName)
{
  if (startup.status != RendererStartupExecutionStatus::SELECTED || !startup.activeBackend ||
      startup.activeWindowingSystem.empty())
    return GraphicsSessionStartupCommitStatus::STARTUP_NOT_COMMITTED;
  if (actualBackend != *startup.activeBackend)
    return GraphicsSessionStartupCommitStatus::BACKEND_IDENTITY_MISMATCH;
  if (actualFactoryName != startup.activeWindowingSystem)
    return GraphicsSessionStartupCommitStatus::WINDOW_SYSTEM_IDENTITY_MISMATCH;

  const auto committed = authority.Commit(actualBackend, std::move(actualWindowSystemName));
  return committed == KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED
             ? GraphicsSessionStartupCommitStatus::COMMITTED
             : GraphicsSessionStartupCommitStatus::AUTHORITY_REJECTED;
}

//! Run one bounded startup admission pass using C1's order and qualified-candidate resolver.
//!
//! A probe may return UNKNOWN or a rejection when its initialization cannot qualify the backend.
//! Such a candidate is retired before another candidate can run. The probe order is provisional;
//! only an eligible result from the C1 resolver can become active.
template<typename Probe, typename Retire>
RendererStartupExecutionResult RunRendererStartupSelection(
    StartupRendererOverride requested,
    std::vector<RendererStartupCandidate> candidates,
    Probe&& probe,
    Retire&& retire)
{
  using namespace KODI::VIDEO::SELECTION;
  RendererStartupExecutionResult result;
  const auto backendOrder = GetRendererStartupAttemptOrder(requested);
  if (backendOrder.empty())
  {
    result.selection = ResolveRendererSelection(requested, {});
    return result;
  }

  std::sort(candidates.begin(), candidates.end(), [](const auto& lhs, const auto& rhs)
            { return lhs.windowingSystem < rhs.windowingSystem; });

  std::vector<RendererCapability> evidence;
  for (const auto backend : GetRendererStartupAttemptOrder(StartupRendererOverride::AUTO))
  {
    const bool available =
        std::any_of(candidates.begin(), candidates.end(),
                    [backend](const auto& candidate) { return candidate.backend == backend; });
    evidence.push_back(
        {backend, available ? CapabilityState::UNKNOWN : CapabilityState::UNAVAILABLE});
  }

  for (const auto backend : backendOrder)
  {
    bool hadCandidate = false;
    CapabilityState lastState = CapabilityState::UNKNOWN;
    for (const auto& candidate : candidates)
    {
      if (candidate.backend != backend)
        continue;
      hadCandidate = true;
      result.attemptedWindowSystems.push_back(candidate.windowingSystem);
      const auto attempt = probe(candidate);
      lastState = attempt.state;
      const auto found = std::find_if(evidence.begin(), evidence.end(), [backend](const auto& item)
                                      { return item.backend == backend; });
      if (found != evidence.end())
        found->state = attempt.state;

      result.selection = ResolveRendererSelection(requested, evidence);
      if (attempt.terminalFailure)
      {
        if (attempt.needsRetirement && !retire(candidate))
          result.status = RendererStartupExecutionStatus::RETIREMENT_FAILED;
        else
          result.status = RendererStartupExecutionStatus::TERMINAL_FAILURE;
        return result;
      }

      if (attempt.state == CapabilityState::QUALIFIED && result.selection.requestCanBeSatisfied &&
          !result.selection.orderedEligibleCandidates.empty() &&
          result.selection.orderedEligibleCandidates.front() == backend)
      {
        result.status = RendererStartupExecutionStatus::SELECTED;
        result.activeBackend = backend;
        result.activeWindowingSystem = candidate.windowingSystem;
        return result;
      }

      if (attempt.needsRetirement && !retire(candidate))
      {
        result.status = RendererStartupExecutionStatus::RETIREMENT_FAILED;
        return result;
      }
    }
    if (hadCandidate)
    {
      const auto found = std::find_if(evidence.begin(), evidence.end(), [backend](const auto& item)
                                      { return item.backend == backend; });
      if (found != evidence.end())
        found->state = lastState;
    }
  }

  result.selection = ResolveRendererSelection(requested, evidence);
  result.status = RendererStartupExecutionStatus::UNSATISFIED;
  return result;
}

struct ParsedRendererPreference
{
  bool valid{true};
  std::optional<StartupRendererOverride> preference;
};

inline ParsedRendererPreference ParseSavedRendererPreference(std::string_view value);

struct EffectiveStartupRendererPreference
{
  bool valid{true};
  StartupRendererOverride value{StartupRendererOverride::AUTO};
  KODI::VIDEO::SELECTION::PreferenceSource source{
      KODI::VIDEO::SELECTION::PreferenceSource::DEFAULT};
};

inline bool IsValidStartupRendererPreference(StartupRendererOverride value) noexcept
{
  return value == StartupRendererOverride::AUTO || value == StartupRendererOverride::GL ||
         value == StartupRendererOverride::VULKAN;
}

//! Resolve precedence before parsing a lower-priority saved value. A valid explicit CLI value
//! therefore remains authoritative even when the stored setting is corrupt.
inline EffectiveStartupRendererPreference ResolveStartupRendererPreference(
    std::optional<StartupRendererOverride> commandLineOverride,
    std::optional<std::string_view> savedValue)
{
  if (commandLineOverride)
    return {IsValidStartupRendererPreference(*commandLineOverride), *commandLineOverride,
            KODI::VIDEO::SELECTION::PreferenceSource::COMMAND_LINE};
  // The previous internal setting used an empty value for Auto. Preserve that
  // legacy representation as the default Auto request during migration.
  if (!savedValue || savedValue->empty())
    return {};

  const auto parsed = ParseSavedRendererPreference(*savedValue);
  if (!parsed.valid || !parsed.preference)
    return {false, StartupRendererOverride::AUTO,
            KODI::VIDEO::SELECTION::PreferenceSource::SAVED};
  return {true, *parsed.preference, KODI::VIDEO::SELECTION::PreferenceSource::SAVED};
}

//! A saved preference can be pending while the committed session remains immutable. Auto prefers
//! Vulkan, so an active OpenGL fallback requires another startup to re-evaluate that preference.
[[nodiscard]] inline bool IsRendererPreferencePendingRestart(
    std::string_view savedValue,
    RenderBackend activeBackend,
    std::optional<StartupRendererOverride> commandLineOverride = std::nullopt)
{
  const auto effective = ResolveStartupRendererPreference(commandLineOverride, savedValue);
  if (!effective.valid || activeBackend == RenderBackend::UNKNOWN)
    return false;

  const auto preference = effective.value;
  if (preference == StartupRendererOverride::AUTO)
    return activeBackend != RenderBackend::VULKAN;

  const RenderBackend requestedBackend = preference == StartupRendererOverride::VULKAN
                                             ? RenderBackend::VULKAN
                                             : RenderBackend::OPENGL;
  return requestedBackend != activeBackend;
}

//! A saved decoder choice must work in the committed session and every backend that the
//! effective next-start renderer preference may commit. Auto can commit either renderer because
//! Vulkan startup qualification may fall back to OpenGL.
[[nodiscard]] inline bool IsDecoderPreferenceCompatibleWithRendererConfiguration(
    StartupDecodeOverride decoder,
    RenderBackend activeBackend,
    StartupRendererOverride nextRendererPreference)
{
  const auto supports = [decoder](RenderBackend backend)
  {
    const auto decision = KODI::VIDEO::SELECTION::ResolveDecoderBackendAttemptOrder(backend, decoder);
    return decision.requestValid && decision.requestCompatible;
  };

  if (activeBackend == RenderBackend::UNKNOWN || !supports(activeBackend))
    return false;

  switch (nextRendererPreference)
  {
    case StartupRendererOverride::VULKAN:
      return supports(RenderBackend::VULKAN);
    case StartupRendererOverride::GL:
      return supports(RenderBackend::OPENGL);
    case StartupRendererOverride::AUTO:
      return supports(RenderBackend::VULKAN) && supports(RenderBackend::OPENGL);
  }
  return false;
}

enum class RendererPreferenceChangeAction
{
  NONE,
  SHOW_RESTART_CONFIRMATION,
  EXPLAIN_COMMAND_LINE_OVERRIDE,
  REQUIRE_DECODER_RESOLUTION,
};

//! Resolve the user-facing response to a real renderer-setting change using the same startup
//! precedence and decoder compatibility rules used by production selection.
[[nodiscard]] inline RendererPreferenceChangeAction ResolveRendererPreferenceChangeAction(
    std::string_view savedRendererPreference,
    std::string_view savedDecoderPreference,
    RenderBackend activeBackend,
    std::optional<StartupRendererOverride> commandLineOverride = std::nullopt)
{
  if (activeBackend == RenderBackend::UNKNOWN)
    return RendererPreferenceChangeAction::NONE;

  const auto saved = ParseSavedRendererPreference(savedRendererPreference);
  if (!saved.valid)
    return RendererPreferenceChangeAction::NONE;

  const auto savedRenderer = saved.preference.value_or(StartupRendererOverride::AUTO);
  if (commandLineOverride && savedRenderer != *commandLineOverride)
    return RendererPreferenceChangeAction::EXPLAIN_COMMAND_LINE_OVERRIDE;

  const auto effective = ResolveStartupRendererPreference(commandLineOverride,
                                                          savedRendererPreference);
  if (!effective.valid ||
      !IsRendererPreferencePendingRestart(savedRendererPreference, activeBackend,
                                          commandLineOverride))
    return RendererPreferenceChangeAction::NONE;

  if (savedDecoderPreference == "vulkan" &&
      !IsDecoderPreferenceCompatibleWithRendererConfiguration(
          StartupDecodeOverride::VULKAN, activeBackend, effective.value))
    return RendererPreferenceChangeAction::REQUIRE_DECODER_RESOLUTION;

  return RendererPreferenceChangeAction::SHOW_RESTART_CONFIRMATION;
}

//! Empty means no saved preference; only known values become an effective saved choice.
inline ParsedRendererPreference ParseSavedRendererPreference(std::string_view value)
{
  if (value.empty())
    return {};
  if (value == "auto")
    return {true, StartupRendererOverride::AUTO};
  if (value == "gl")
    return {true, StartupRendererOverride::GL};
  if (value == "vulkan")
    return {true, StartupRendererOverride::VULKAN};
  return {false, std::nullopt};
}
