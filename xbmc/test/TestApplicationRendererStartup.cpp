/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "application/ApplicationRendererSelection.h"
#include "application/ApplicationPresentationPolicy.h"
#include "platform/linux/AnvVideoDecodeStartup.h"
#include "cores/VideoPlayer/VideoOutputAuthority.h"
#include "rendering/gl/RenderSystemGL.h"
#include "windowing/WindowSystemFactory.h"
#include "windowing/wayland/WinSystemWaylandEGLContextGL.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"

#include <algorithm>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
using KODI::VIDEO::SELECTION::CapabilityState;
using KODI::VIDEO::SELECTION::PreferenceLayers;
using KODI::VIDEO::SELECTION::PreferenceSource;
using KODI::VIDEO::SELECTION::ResolvePreference;

RendererStartupProbeResult Probe(CapabilityState state, bool needsRetirement = false)
{
  return {state, needsRetirement, false};
}

} // namespace

TEST(TestApplicationRendererStartup, AutoUsesVulkanBeforeOpenGl)
{
  std::vector<std::string> attempted;
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::AUTO,
      {{"wayland", RenderBackend::OPENGL}, {"wayland-vulkan", RenderBackend::VULKAN}},
      [&](const auto& candidate)
      {
        attempted.push_back(candidate.windowingSystem);
        return Probe(CapabilityState::QUALIFIED);
      },
      [](const auto&) { return true; });

  ASSERT_EQ(result.status, RendererStartupExecutionStatus::SELECTED);
  ASSERT_TRUE(result.activeBackend);
  EXPECT_EQ(*result.activeBackend, RenderBackend::VULKAN);
  EXPECT_EQ(attempted, (std::vector<std::string>{"wayland-vulkan"}));
}

TEST(TestApplicationRendererStartup, AutoFallbackPublishesOnlyTheCommittedOpenGlSession)
{
  std::vector<std::string> events;
  const auto startup = RunRendererStartupSelection(
      StartupRendererOverride::AUTO,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [&](const auto& candidate)
      {
        events.push_back("initialize:" + candidate.windowingSystem);
        return Probe(candidate.backend == RenderBackend::VULKAN ? CapabilityState::UNAVAILABLE
                                                                : CapabilityState::QUALIFIED,
                     candidate.backend == RenderBackend::VULKAN);
      },
      [&](const auto& candidate)
      {
        events.push_back("retire:" + candidate.windowingSystem);
        return true;
      });

  ASSERT_EQ(startup.status, RendererStartupExecutionStatus::SELECTED);
  KODI::RENDERING::CGraphicsSessionAuthority authority;
  EXPECT_EQ(CommitGraphicsSessionFromStartup(authority, startup, RenderBackend::OPENGL,
                                             "wayland", "wayland"),
            GraphicsSessionStartupCommitStatus::COMMITTED);
  const auto active = authority.Snapshot();
  ASSERT_TRUE(active);
  EXPECT_EQ(active->Backend(), RenderBackend::OPENGL);
  EXPECT_EQ(active->WindowSystem(), "wayland");
  EXPECT_FALSE(active->ExecutionContext());
  EXPECT_EQ(events, (std::vector<std::string>{"initialize:wayland-vulkan",
                                              "retire:wayland-vulkan", "initialize:wayland"}));
}

TEST(TestApplicationRendererStartup, FailedExplicitVulkanDoesNotPublishOpenGlAuthority)
{
  const auto startup = RunRendererStartupSelection(
      StartupRendererOverride::VULKAN, {{"wayland-vulkan", RenderBackend::VULKAN}},
      [](const auto&) { return Probe(CapabilityState::UNAVAILABLE); },
      [](const auto&) { return true; });

  ASSERT_NE(startup.status, RendererStartupExecutionStatus::SELECTED);
  KODI::RENDERING::CGraphicsSessionAuthority authority;
  EXPECT_EQ(CommitGraphicsSessionFromStartup(authority, startup, RenderBackend::OPENGL,
                                             "wayland", "wayland"),
            GraphicsSessionStartupCommitStatus::STARTUP_NOT_COMMITTED);
  EXPECT_FALSE(authority.Snapshot());
}

TEST(TestApplicationRendererStartup, StartupPublicationRejectsActualBackendMismatch)
{
  const auto startup = RunRendererStartupSelection(
      StartupRendererOverride::VULKAN, {{"wayland-vulkan", RenderBackend::VULKAN}},
      [](const auto&) { return Probe(CapabilityState::QUALIFIED); },
      [](const auto&) { return true; });
  ASSERT_EQ(startup.status, RendererStartupExecutionStatus::SELECTED);

  KODI::RENDERING::CGraphicsSessionAuthority authority;
  EXPECT_EQ(CommitGraphicsSessionFromStartup(authority, startup, RenderBackend::OPENGL,
                                             "wayland-vulkan", "wayland-vulkan"),
            GraphicsSessionStartupCommitStatus::BACKEND_IDENTITY_MISMATCH);
  EXPECT_FALSE(authority.Snapshot());
}

TEST(TestApplicationRendererStartup, StartupPublicationRejectsWrongWindowSystemIdentity)
{
  const auto startup = RunRendererStartupSelection(
      StartupRendererOverride::GL, {{"wayland", RenderBackend::OPENGL}},
      [](const auto&) { return Probe(CapabilityState::QUALIFIED); },
      [](const auto&) { return true; });
  ASSERT_EQ(startup.status, RendererStartupExecutionStatus::SELECTED);

  KODI::RENDERING::CGraphicsSessionAuthority authority;
  EXPECT_EQ(CommitGraphicsSessionFromStartup(authority, startup, RenderBackend::OPENGL,
                                             "x11", "wayland"),
            GraphicsSessionStartupCommitStatus::WINDOW_SYSTEM_IDENTITY_MISMATCH);
  EXPECT_FALSE(authority.Snapshot());
}

TEST(TestApplicationRendererStartup, RegistrationOrderDoesNotChangeBackendOrFactoryOrder)
{
  const auto run = [](std::vector<RendererStartupCandidate> candidates)
  {
    std::vector<std::string> attempted;
    const auto result = RunRendererStartupSelection(
        StartupRendererOverride::AUTO, std::move(candidates),
        [&](const auto& candidate)
        {
          attempted.push_back(candidate.windowingSystem);
          return Probe(candidate.backend == RenderBackend::VULKAN
                           ? CapabilityState::UNAVAILABLE
                           : (candidate.windowingSystem == "a-wayland-gl"
                                  ? CapabilityState::QUALIFIED
                                  : CapabilityState::UNQUALIFIED),
                       true);
        },
        [](const auto&) { return true; });
    return std::pair{result.activeBackend, attempted};
  };

  const std::vector<RendererStartupCandidate> candidates{{"z-x11-gl", RenderBackend::OPENGL},
                                                         {"wayland-vulkan", RenderBackend::VULKAN},
                                                         {"a-wayland-gl", RenderBackend::OPENGL}};
  const auto forward = run(candidates);
  auto reversed = candidates;
  std::reverse(reversed.begin(), reversed.end());
  const auto backward = run(reversed);
  EXPECT_EQ(forward, backward);
  ASSERT_TRUE(forward.first);
  EXPECT_EQ(*forward.first, RenderBackend::OPENGL);
  EXPECT_EQ(forward.second, (std::vector<std::string>{"wayland-vulkan", "a-wayland-gl"}));
}

TEST(TestApplicationRendererStartup, FactoryIdentityFilterFindsExactBackendAcrossDuplicateNames)
{
  using KODI::WINDOWING::CWindowSystemFactory;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandEGLContextGL;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  const auto checkOrder = [](const std::string& name, bool vulkanFirst)
  {
    const auto registerGl = [&]
    {
      CWindowSystemFactory::RegisterWindowSystem(CWinSystemWaylandEGLContextGL::CreateWinSystem,
                                                 name);
    };
    const auto registerVulkan = [&]
    { CWindowSystemFactory::RegisterWindowSystem(CWinSystemWaylandVulkan::CreateWinSystem, name); };
    if (vulkanFirst)
    {
      registerVulkan();
      registerGl();
    }
    else
    {
      registerGl();
      registerVulkan();
    }

    auto vulkan = CWindowSystemFactory::CreateWindowSystem(
        name,
        [](CWinSystemBase& system)
        {
          const auto* renderSystem = system.GetRenderSystem();
          return renderSystem && renderSystem->GetRenderBackend() == RenderBackend::VULKAN;
        });
    auto gl = CWindowSystemFactory::CreateWindowSystem(
        name, [](CWinSystemBase& system)
        { return dynamic_cast<CRenderSystemGL*>(system.GetRenderSystem()) != nullptr; });
    return vulkan && gl && vulkan->GetRenderSystem()->GetRenderBackend() == RenderBackend::VULKAN &&
           dynamic_cast<CRenderSystemGL*>(gl->GetRenderSystem()) != nullptr;
  };

  EXPECT_TRUE(checkOrder("c2-renderer-vulkan-first", true));
  EXPECT_TRUE(checkOrder("c2-renderer-gl-first", false));
}

TEST(TestApplicationRendererStartup, VulkanUnavailableOrUnqualifiedFallsBackToOpenGl)
{
  for (const auto vulkanState : {CapabilityState::UNAVAILABLE, CapabilityState::UNQUALIFIED})
  {
    std::vector<RenderBackend> attempted;
    const auto result = RunRendererStartupSelection(
        StartupRendererOverride::AUTO,
        {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
        [&](const auto& candidate)
        {
          attempted.push_back(candidate.backend);
          return Probe(candidate.backend == RenderBackend::VULKAN ? vulkanState
                                                                  : CapabilityState::QUALIFIED,
                       true);
        },
        [](const auto&) { return true; });
    ASSERT_EQ(result.status, RendererStartupExecutionStatus::SELECTED);
    EXPECT_EQ(result.activeBackend, RenderBackend::OPENGL);
    EXPECT_EQ(attempted,
              (std::vector<RenderBackend>{RenderBackend::VULKAN, RenderBackend::OPENGL}));
  }
}

TEST(TestApplicationRendererStartup, ExplicitOpenGlSucceedsWithoutAttemptingVulkan)
{
  std::vector<RenderBackend> attempted;
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::GL,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [&](const auto& candidate)
      {
        attempted.push_back(candidate.backend);
        return Probe(CapabilityState::QUALIFIED);
      },
      [](const auto&) { return true; });
  ASSERT_EQ(result.status, RendererStartupExecutionStatus::SELECTED);
  EXPECT_EQ(result.activeBackend, RenderBackend::OPENGL);
  EXPECT_EQ(attempted, (std::vector<RenderBackend>{RenderBackend::OPENGL}));
}

TEST(TestApplicationRendererStartup, ExplicitVulkanSucceedsWithoutAttemptingOpenGl)
{
  std::vector<RenderBackend> attempted;
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::VULKAN,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [&](const auto& candidate)
      {
        attempted.push_back(candidate.backend);
        return Probe(CapabilityState::QUALIFIED);
      },
      [](const auto&) { return true; });
  ASSERT_EQ(result.status, RendererStartupExecutionStatus::SELECTED);
  EXPECT_EQ(result.activeBackend, RenderBackend::VULKAN);
  EXPECT_EQ(attempted, (std::vector<RenderBackend>{RenderBackend::VULKAN}));
}

TEST(TestApplicationRendererStartup, SoftwareVulkanIsRetiredBeforeOpenGlFallback)
{
  std::vector<std::string> events;
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::AUTO,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [&](const auto& candidate)
      {
        events.push_back("init:" + candidate.windowingSystem);
        return Probe(candidate.backend == RenderBackend::VULKAN
                         ? CapabilityState::SOFTWARE_IMPLEMENTATION
                         : CapabilityState::QUALIFIED,
                     candidate.backend == RenderBackend::VULKAN);
      },
      [&](const auto& candidate)
      {
        events.push_back("retire:" + candidate.windowingSystem);
        return true;
      });
  ASSERT_EQ(result.status, RendererStartupExecutionStatus::SELECTED);
  EXPECT_EQ(result.activeBackend, RenderBackend::OPENGL);
  EXPECT_EQ(events, (std::vector<std::string>{"init:wayland-vulkan", "retire:wayland-vulkan",
                                              "init:wayland"}));
}

TEST(TestApplicationRendererStartup, PartialVulkanFailureIsRetiredBeforeOpenGlStarts)
{
  std::vector<std::string> events;
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::AUTO,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [&](const auto& candidate)
      {
        events.push_back("init:" + candidate.windowingSystem);
        return Probe(candidate.backend == RenderBackend::VULKAN ? CapabilityState::UNAVAILABLE
                                                                : CapabilityState::QUALIFIED,
                     candidate.backend == RenderBackend::VULKAN);
      },
      [&](const auto& candidate)
      {
        events.push_back("retire:" + candidate.windowingSystem);
        return true;
      });

  ASSERT_EQ(result.status, RendererStartupExecutionStatus::SELECTED);
  EXPECT_EQ(result.activeBackend, RenderBackend::OPENGL);
  EXPECT_EQ(events, (std::vector<std::string>{"init:wayland-vulkan", "retire:wayland-vulkan",
                                              "init:wayland"}));
}

TEST(TestApplicationRendererStartup, FailedRetirementStopsFallback)
{
  std::vector<std::string> attempted;
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::AUTO,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [&](const auto& candidate)
      {
        attempted.push_back(candidate.windowingSystem);
        return Probe(CapabilityState::UNAVAILABLE, true);
      },
      [](const auto&) { return false; });

  EXPECT_EQ(result.status, RendererStartupExecutionStatus::RETIREMENT_FAILED);
  EXPECT_FALSE(result.activeBackend);
  EXPECT_EQ(attempted, (std::vector<std::string>{"wayland-vulkan"}));
}

TEST(TestApplicationRendererStartup, ExplicitRendererFailureNeverSubstitutes)
{
  for (const auto requested : {StartupRendererOverride::VULKAN, StartupRendererOverride::GL})
  {
    std::vector<RenderBackend> attempted;
    const auto result = RunRendererStartupSelection(
        requested, {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
        [&](const auto& candidate)
        {
          attempted.push_back(candidate.backend);
          return Probe(CapabilityState::UNAVAILABLE, true);
        },
        [](const auto&) { return true; });
    EXPECT_EQ(result.status, RendererStartupExecutionStatus::UNSATISFIED);
    EXPECT_FALSE(result.activeBackend);
    EXPECT_EQ(attempted, (std::vector<RenderBackend>{requested == StartupRendererOverride::VULKAN
                                                         ? RenderBackend::VULKAN
                                                         : RenderBackend::OPENGL}));
  }
}

TEST(TestApplicationRendererStartup, NeitherBackendAndUnknownQualificationFailClosed)
{
  const auto neither = RunRendererStartupSelection(
      StartupRendererOverride::AUTO, {}, [](const auto&)
      { return Probe(CapabilityState::UNKNOWN); }, [](const auto&) { return true; });
  EXPECT_EQ(neither.status, RendererStartupExecutionStatus::UNSATISFIED);
  EXPECT_EQ(neither.selection.requestRejection,
            KODI::VIDEO::SELECTION::RejectionReason::BACKEND_UNAVAILABLE);

  const auto unknown = RunRendererStartupSelection(
      StartupRendererOverride::VULKAN, {{"wayland-vulkan", RenderBackend::VULKAN}}, [](const auto&)
      { return Probe(CapabilityState::UNKNOWN, true); }, [](const auto&) { return true; });
  EXPECT_EQ(unknown.status, RendererStartupExecutionStatus::UNSATISFIED);
  EXPECT_EQ(unknown.selection.requestRejection,
            KODI::VIDEO::SELECTION::RejectionReason::UNKNOWN_QUALIFICATION);
}

TEST(TestApplicationRendererStartup, BothBackendsUnavailableHaveStableReason)
{
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::AUTO,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [](const auto&) { return Probe(CapabilityState::UNAVAILABLE, true); },
      [](const auto&) { return true; });
  EXPECT_EQ(result.status, RendererStartupExecutionStatus::UNSATISFIED);
  EXPECT_EQ(result.selection.requestRejection,
            KODI::VIDEO::SELECTION::RejectionReason::BACKEND_UNAVAILABLE);
}

TEST(TestApplicationRendererStartup, BackendIdentityMismatchCannotQualifyExplicitRequest)
{
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::VULKAN,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [](const auto&) { return Probe(CapabilityState::BACKEND_IDENTITY_MISMATCH, true); },
      [](const auto&) { return true; });
  EXPECT_EQ(result.status, RendererStartupExecutionStatus::UNSATISFIED);
  EXPECT_FALSE(result.activeBackend);
  EXPECT_EQ(result.selection.requestRejection,
            KODI::VIDEO::SELECTION::RejectionReason::BACKEND_IDENTITY_MISMATCH);
}

TEST(TestApplicationRendererStartup, ConflictingExplicitBackendAndWindowingAreRejected)
{
  const auto systems = std::vector<std::string>{"wayland-vulkan", "wayland"};
  const auto conflict =
      ResolveRendererWindowSystem(StartupRendererOverride::VULKAN, systems, "wayland");
  EXPECT_FALSE(conflict.windowing);
  EXPECT_EQ(conflict.error, "renderer conflicts with --windowing");
}

TEST(TestApplicationRendererStartup, SavedAndCommandLinePreferencePrecedenceIsExact)
{
  const auto savedGl = ParseSavedRendererPreference("gl");
  ASSERT_TRUE(savedGl.valid);
  auto effective = ResolvePreference(PreferenceLayers<StartupRendererOverride>{
      std::nullopt, savedGl.preference, StartupRendererOverride::AUTO});
  EXPECT_EQ(effective.value, StartupRendererOverride::GL);
  EXPECT_EQ(effective.source, PreferenceSource::SAVED);

  effective = ResolvePreference(PreferenceLayers<StartupRendererOverride>{
      StartupRendererOverride::AUTO, savedGl.preference, StartupRendererOverride::AUTO});
  EXPECT_EQ(effective.value, StartupRendererOverride::AUTO);
  EXPECT_EQ(effective.source, PreferenceSource::COMMAND_LINE);

  effective = ResolvePreference(PreferenceLayers<StartupRendererOverride>{
      StartupRendererOverride::VULKAN, StartupRendererOverride::AUTO,
      StartupRendererOverride::AUTO});
  EXPECT_EQ(effective.value, StartupRendererOverride::VULKAN);
  EXPECT_EQ(effective.source, PreferenceSource::COMMAND_LINE);

  effective = ResolvePreference(PreferenceLayers<StartupRendererOverride>{
      StartupRendererOverride::GL, savedGl.preference, StartupRendererOverride::AUTO});
  EXPECT_EQ(effective.value, StartupRendererOverride::GL);
  EXPECT_EQ(effective.source, PreferenceSource::COMMAND_LINE);

  const auto savedAuto = ParseSavedRendererPreference("auto");
  ASSERT_TRUE(savedAuto.valid);
  effective = ResolvePreference(PreferenceLayers<StartupRendererOverride>{
      std::nullopt, savedAuto.preference, StartupRendererOverride::AUTO});
  EXPECT_EQ(effective.value, StartupRendererOverride::AUTO);
  EXPECT_EQ(effective.source, PreferenceSource::SAVED);

  effective = ResolvePreference(PreferenceLayers<StartupRendererOverride>{
      std::nullopt, std::nullopt, StartupRendererOverride::AUTO});
  EXPECT_EQ(effective.value, StartupRendererOverride::AUTO);
  EXPECT_EQ(effective.source, PreferenceSource::DEFAULT);
}

TEST(TestApplicationRendererStartup, RendererPreferenceRestartRequirementUsesCommittedBackend)
{
  EXPECT_FALSE(IsRendererPreferencePendingRestart("auto", RenderBackend::VULKAN));
  EXPECT_TRUE(IsRendererPreferencePendingRestart("auto", RenderBackend::OPENGL));
  EXPECT_TRUE(IsRendererPreferencePendingRestart("gl", RenderBackend::VULKAN));
  EXPECT_FALSE(IsRendererPreferencePendingRestart("gl", RenderBackend::OPENGL));
  EXPECT_FALSE(IsRendererPreferencePendingRestart("vulkan", RenderBackend::VULKAN));
  EXPECT_TRUE(IsRendererPreferencePendingRestart("vulkan", RenderBackend::OPENGL));
  EXPECT_FALSE(IsRendererPreferencePendingRestart("invalid", RenderBackend::OPENGL));

  KODI::RENDERING::CGraphicsSessionAuthority authority;
  ASSERT_EQ(authority.Commit(RenderBackend::VULKAN, "wayland-vulkan"),
            KODI::RENDERING::GraphicsSessionCommitStatus::COMMITTED);
  const auto committedSession = authority.Snapshot();
  ASSERT_TRUE(committedSession);
  EXPECT_TRUE(IsRendererPreferencePendingRestart("gl", committedSession->Backend()));
  const auto stillActive = authority.Snapshot();
  ASSERT_TRUE(stillActive);
  EXPECT_EQ(stillActive->Backend(), RenderBackend::VULKAN);
  EXPECT_TRUE(authority.IsCurrent(*committedSession));
}

TEST(TestApplicationRendererStartup, RendererRestartRequirementHonoursCommandLinePrecedence)
{
  EXPECT_FALSE(IsRendererPreferencePendingRestart("gl", RenderBackend::VULKAN,
                                                  StartupRendererOverride::VULKAN));
  EXPECT_TRUE(IsRendererPreferencePendingRestart("auto", RenderBackend::OPENGL,
                                                 StartupRendererOverride::AUTO));
  EXPECT_FALSE(IsRendererPreferencePendingRestart("auto", RenderBackend::VULKAN,
                                                  StartupRendererOverride::AUTO));
  EXPECT_TRUE(IsRendererPreferencePendingRestart("vulkan", RenderBackend::OPENGL,
                                                 std::nullopt));
}

TEST(TestApplicationRendererStartup, DecoderPreferenceMustMatchActiveAndNextRenderer)
{
  EXPECT_TRUE(IsDecoderPreferenceCompatibleWithRendererConfiguration(
      StartupDecodeOverride::VULKAN, RenderBackend::VULKAN, StartupRendererOverride::VULKAN));
  EXPECT_FALSE(IsDecoderPreferenceCompatibleWithRendererConfiguration(
      StartupDecodeOverride::VULKAN, RenderBackend::VULKAN, StartupRendererOverride::GL));
  EXPECT_FALSE(IsDecoderPreferenceCompatibleWithRendererConfiguration(
      StartupDecodeOverride::VULKAN, RenderBackend::VULKAN, StartupRendererOverride::AUTO));
  EXPECT_FALSE(IsDecoderPreferenceCompatibleWithRendererConfiguration(
      StartupDecodeOverride::VULKAN, RenderBackend::OPENGL, StartupRendererOverride::VULKAN));
  EXPECT_FALSE(IsDecoderPreferenceCompatibleWithRendererConfiguration(
      StartupDecodeOverride::VULKAN, RenderBackend::OPENGL, StartupRendererOverride::GL));
  EXPECT_TRUE(IsDecoderPreferenceCompatibleWithRendererConfiguration(
      StartupDecodeOverride::AUTO, RenderBackend::OPENGL, StartupRendererOverride::AUTO));
  EXPECT_TRUE(IsDecoderPreferenceCompatibleWithRendererConfiguration(
      StartupDecodeOverride::VAAPI, RenderBackend::VULKAN, StartupRendererOverride::GL));
}

TEST(TestApplicationRendererStartup, RendererPreferenceUpdateChoosesCorrectUserPrompt)
{
  using Action = RendererPreferenceChangeAction;
  EXPECT_EQ(ResolveRendererPreferenceChangeAction("vulkan", "auto", RenderBackend::VULKAN),
            Action::NONE);
  EXPECT_EQ(ResolveRendererPreferenceChangeAction("auto", "auto", RenderBackend::VULKAN),
            Action::NONE);
  EXPECT_EQ(ResolveRendererPreferenceChangeAction("gl", "auto", RenderBackend::VULKAN),
            Action::SHOW_RESTART_CONFIRMATION);
  EXPECT_EQ(ResolveRendererPreferenceChangeAction("auto", "auto", RenderBackend::OPENGL),
            Action::SHOW_RESTART_CONFIRMATION);
  EXPECT_EQ(ResolveRendererPreferenceChangeAction("gl", "auto", RenderBackend::OPENGL),
            Action::NONE);
  EXPECT_EQ(ResolveRendererPreferenceChangeAction("gl", "vulkan", RenderBackend::VULKAN),
            Action::REQUIRE_DECODER_RESOLUTION);
  EXPECT_EQ(ResolveRendererPreferenceChangeAction("gl", "auto", RenderBackend::VULKAN,
                                                   StartupRendererOverride::VULKAN),
            Action::EXPLAIN_COMMAND_LINE_OVERRIDE);
  EXPECT_EQ(ResolveRendererPreferenceChangeAction("auto", "auto", RenderBackend::OPENGL,
                                                   StartupRendererOverride::AUTO),
            Action::SHOW_RESTART_CONFIRMATION);
}

TEST(TestApplicationRendererStartup, InvalidSavedPreferenceIsRejected)
{
  EXPECT_FALSE(ParseSavedRendererPreference("legacy-renderer").valid);
  EXPECT_FALSE(ParseSavedRendererPreference("legacy-renderer").preference);
  EXPECT_TRUE(ParseSavedRendererPreference("").valid);
  EXPECT_FALSE(ParseSavedRendererPreference("").preference);
}

TEST(TestApplicationRendererStartup, WindowingFallbackUsesWaylandRouteBeforeFactoryOrder)
{
  const auto environment = StartupWindowSystemEnvironment{true, true};
  const std::vector<std::string> forward{"gbm", "wayland-vulkan", "x11", "wayland"};
  auto reverse = forward;
  std::reverse(reverse.begin(), reverse.end());
  const auto first = ResolveStartupWindowSystems(forward, environment, {});
  const auto second = ResolveStartupWindowSystems(reverse, environment, {});
  ASSERT_TRUE(first.IsUsable());
  EXPECT_EQ(first.route, second.route);
  EXPECT_EQ(first.rejection, second.rejection);
  EXPECT_EQ(first.eligibleWindowSystems, second.eligibleWindowSystems);
  EXPECT_EQ(first.route, StartupWindowSystemRoute::WAYLAND);
  EXPECT_EQ(first.eligibleWindowSystems,
            (std::vector<std::string>{"wayland", "wayland-vulkan"}));

  const std::vector<RendererStartupCandidate> registered{
      {"gbm", RenderBackend::OPENGL},
      {"wayland-vulkan", RenderBackend::VULKAN},
      {"wayland", RenderBackend::OPENGL}};
  std::vector<RendererStartupCandidate> candidates;
  for (const auto& name : first.eligibleWindowSystems)
    for (const auto& candidate : registered)
      if (candidate.windowingSystem == name)
        candidates.push_back(candidate);
  std::vector<std::string> attempted;
  const auto startup = RunRendererStartupSelection(
      StartupRendererOverride::AUTO, std::move(candidates),
      [&](const auto& candidate)
      {
        attempted.push_back(candidate.windowingSystem);
        return Probe(candidate.backend == RenderBackend::VULKAN ? CapabilityState::UNAVAILABLE
                                                                : CapabilityState::QUALIFIED,
                     candidate.backend == RenderBackend::VULKAN);
      },
      [](const auto&) { return true; });
  ASSERT_EQ(startup.status, RendererStartupExecutionStatus::SELECTED);
  EXPECT_EQ(startup.activeBackend, RenderBackend::OPENGL);
  EXPECT_EQ(attempted, (std::vector<std::string>{"wayland-vulkan", "wayland"}));
  EXPECT_EQ(std::count(attempted.begin(), attempted.end(), "gbm"), 0);
}

TEST(TestApplicationRendererStartup, X11AndDirectGbmUseTheirOwnEnvironments)
{
  const auto available = std::vector<std::string>{"gbm", "x11", "wayland", "wayland-vulkan"};
  const auto x11 = ResolveStartupWindowSystems(available, {false, true}, {});
  ASSERT_TRUE(x11.IsUsable());
  EXPECT_EQ(x11.route, StartupWindowSystemRoute::X11);
  EXPECT_EQ(x11.eligibleWindowSystems, (std::vector<std::string>{"x11"}));

  const auto gbm = ResolveStartupWindowSystems(available, {false, false}, {});
  ASSERT_TRUE(gbm.IsUsable());
  EXPECT_EQ(gbm.route, StartupWindowSystemRoute::GBM);
  EXPECT_EQ(gbm.eligibleWindowSystems, (std::vector<std::string>{"gbm"}));

  const auto explicitX11 = ResolveStartupWindowSystems(available, {true, true}, "x11");
  ASSERT_TRUE(explicitX11.IsUsable());
  EXPECT_EQ(explicitX11.eligibleWindowSystems, (std::vector<std::string>{"x11"}));
  const auto explicitGbm = ResolveStartupWindowSystems(available, {false, false}, "gbm");
  ASSERT_TRUE(explicitGbm.IsUsable());
  EXPECT_EQ(explicitGbm.eligibleWindowSystems, (std::vector<std::string>{"gbm"}));
}

TEST(TestApplicationRendererStartup, ExplicitAndUnavailableWindowingRequestsFailClosed)
{
  const std::vector<std::string> available{"gbm", "wayland-vulkan", "wayland"};
  const auto unavailable = ResolveStartupWindowSystems(available, {true, false}, "x11");
  EXPECT_EQ(unavailable.rejection, StartupWindowSystemRejection::FACTORY_UNAVAILABLE);

  const auto incompatibleGbm = ResolveStartupWindowSystems(available, {true, false}, "gbm");
  EXPECT_EQ(incompatibleGbm.rejection, StartupWindowSystemRejection::SESSION_INCOMPATIBLE);

  const auto unknown = ResolveStartupWindowSystems(available, {true, false}, "fbdev");
  EXPECT_EQ(unknown.rejection, StartupWindowSystemRejection::UNSUPPORTED_WINDOW_SYSTEM);

  const auto noWaylandFallback = ResolveStartupWindowSystems({"gbm", "wayland-vulkan"},
                                                              {true, false}, {});
  ASSERT_TRUE(noWaylandFallback.IsUsable());
  EXPECT_EQ(noWaylandFallback.eligibleWindowSystems,
            (std::vector<std::string>{"wayland-vulkan"}));
  std::vector<RenderBackend> attempted;
  const auto startup = RunRendererStartupSelection(
      StartupRendererOverride::AUTO, {{"wayland-vulkan", RenderBackend::VULKAN}},
      [&](const auto& candidate)
      {
        attempted.push_back(candidate.backend);
        return Probe(CapabilityState::UNAVAILABLE, true);
      },
      [](const auto&) { return true; });
  EXPECT_EQ(startup.status, RendererStartupExecutionStatus::UNSATISFIED);
  EXPECT_EQ(attempted, (std::vector<RenderBackend>{RenderBackend::VULKAN}));
}

TEST(TestApplicationRendererStartup, ExplicitWindowingDeduplicatesFactoriesAndKeepsBackendExact)
{
  const auto selected = ResolveStartupWindowSystems(
      {"wayland", "wayland-vulkan", "wayland", "gbm"}, {true, true}, "wayland-vulkan");
  ASSERT_TRUE(selected.IsUsable());
  EXPECT_EQ(selected.eligibleWindowSystems, (std::vector<std::string>{"wayland-vulkan"}));
  const auto conflict =
      ResolveRendererWindowSystem(StartupRendererOverride::GL, selected.eligibleWindowSystems,
                                  "wayland-vulkan");
  EXPECT_FALSE(conflict.windowing);
}

TEST(TestApplicationRendererStartup, InvalidSavedValueDoesNotOverrideValidCommandLinePreference)
{
  for (const auto cli : {StartupRendererOverride::AUTO, StartupRendererOverride::GL,
                         StartupRendererOverride::VULKAN})
  {
    const auto effective = ResolveStartupRendererPreference(cli, "invalid-saved-value");
    ASSERT_TRUE(effective.valid);
    EXPECT_EQ(effective.value, cli);
    EXPECT_EQ(effective.source, PreferenceSource::COMMAND_LINE);
  }

  const auto savedInvalid = ResolveStartupRendererPreference(std::nullopt, "invalid-saved-value");
  EXPECT_FALSE(savedInvalid.valid);
  EXPECT_EQ(savedInvalid.source, PreferenceSource::SAVED);

  const auto savedVulkan = ResolveStartupRendererPreference(std::nullopt, "vulkan");
  EXPECT_TRUE(savedVulkan.valid);
  EXPECT_EQ(savedVulkan.value, StartupRendererOverride::VULKAN);
  EXPECT_EQ(savedVulkan.source, PreferenceSource::SAVED);

  const auto explicitAuto = ResolveStartupRendererPreference(StartupRendererOverride::AUTO, "gl");
  EXPECT_TRUE(explicitAuto.valid);
  EXPECT_EQ(explicitAuto.value, StartupRendererOverride::AUTO);
  EXPECT_EQ(explicitAuto.source, PreferenceSource::COMMAND_LINE);

  const auto defaultPreference = ResolveStartupRendererPreference(std::nullopt, std::nullopt);
  EXPECT_TRUE(defaultPreference.valid);
  EXPECT_EQ(defaultPreference.value, StartupRendererOverride::AUTO);
  EXPECT_EQ(defaultPreference.source, PreferenceSource::DEFAULT);
}

TEST(TestApplicationRendererStartup, AttemptsAreBoundedAndSuccessfulCandidateIsNotRepeated)
{
  int successfulGlInitializations = 0;
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::AUTO,
      {{"wayland-vulkan", RenderBackend::VULKAN},
       {"a-gl", RenderBackend::OPENGL},
       {"z-gl", RenderBackend::OPENGL}},
      [&](const auto& candidate)
      {
        if (candidate.backend == RenderBackend::OPENGL)
          ++successfulGlInitializations;
        return Probe(candidate.backend == RenderBackend::VULKAN ? CapabilityState::UNAVAILABLE
                                                                : CapabilityState::QUALIFIED,
                     true);
      },
      [](const auto&) { return true; });

  EXPECT_EQ(result.status, RendererStartupExecutionStatus::SELECTED);
  EXPECT_EQ(result.activeWindowingSystem, "a-gl");
  EXPECT_EQ(successfulGlInitializations, 1);
  EXPECT_LE(result.attemptedWindowSystems.size(), 3u);
}

TEST(TestApplicationRendererStartup, TerminalApplicationFailureDoesNotTryAnotherBackend)
{
  std::vector<RenderBackend> attempted;
  const auto result = RunRendererStartupSelection(
      StartupRendererOverride::AUTO,
      {{"wayland-vulkan", RenderBackend::VULKAN}, {"wayland", RenderBackend::OPENGL}},
      [&](const auto& candidate)
      {
        attempted.push_back(candidate.backend);
        return RendererStartupProbeResult{CapabilityState::UNAVAILABLE, true, true};
      },
      [](const auto&) { return true; });
  EXPECT_EQ(result.status, RendererStartupExecutionStatus::TERMINAL_FAILURE);
  EXPECT_EQ(attempted, (std::vector<RenderBackend>{RenderBackend::VULKAN}));
}

TEST(TestApplicationRendererStartup, AnvDecodeStartupOnlyEnablesForVulkanWithIntelRenderNode)
{
  using namespace KODI::PLATFORM::LINUX;
  int probes = 0;
  int writes = 0;
  const auto intel = [&]
  {
    ++probes;
    return true;
  };
  const auto other = [&]
  {
    ++probes;
    return false;
  };
  const auto enable = [&]
  {
    ++writes;
    return true;
  };

  EXPECT_EQ(PrepareAnvVideoDecodeStartup(false, nullptr, intel, enable),
            AnvVideoDecodeStartupResult::NOT_APPLICABLE);
  EXPECT_EQ(probes, 0);
  EXPECT_EQ(PrepareAnvVideoDecodeStartup(true, nullptr, other, enable),
            AnvVideoDecodeStartupResult::NOT_APPLICABLE);
  EXPECT_EQ(writes, 0);
  EXPECT_EQ(PrepareAnvVideoDecodeStartup(true, nullptr, intel, enable),
            AnvVideoDecodeStartupResult::ENABLED);
  EXPECT_EQ(probes, 2);
  EXPECT_EQ(writes, 1);
}

TEST(TestApplicationRendererStartup, AnvDecodeStartupPreservesExplicitEnvironment)
{
  using namespace KODI::PLATFORM::LINUX;
  const auto mustNotRun = []
  {
    ADD_FAILURE();
    return true;
  };
  for (const char* value : {"", "video-decode", "video-encode", "no-sparse"})
    EXPECT_EQ(PrepareAnvVideoDecodeStartup(true, value, mustNotRun, mustNotRun),
              AnvVideoDecodeStartupResult::EXTERNAL_CONFIGURATION);
}

TEST(TestApplicationRendererStartup, AnvDecodeStartupReportsEnvironmentWriteFailure)
{
  using namespace KODI::PLATFORM::LINUX;
  EXPECT_EQ(PrepareAnvVideoDecodeStartup(true, nullptr, [] { return true; },
                                        [] { return false; }),
            AnvVideoDecodeStartupResult::FAILED);
}

TEST(TestApplicationRendererStartup, AnvDecodeStartupAcceptsOnlyRenderNodeNames)
{
  using KODI::PLATFORM::LINUX::IsDrmRenderNode;
  EXPECT_TRUE(IsDrmRenderNode("renderD128"));
  EXPECT_TRUE(IsDrmRenderNode("renderD129"));
  EXPECT_FALSE(IsDrmRenderNode("card0"));
  EXPECT_FALSE(IsDrmRenderNode("card0-DP-1"));
  EXPECT_FALSE(IsDrmRenderNode("renderD"));
  EXPECT_FALSE(IsDrmRenderNode("renderD128-extra"));
}
