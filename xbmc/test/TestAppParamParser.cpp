/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "CompileInfo.h"
#include "application/AppParamParser.h"
#include "application/AppParams.h"
#include "application/ApplicationRendererSelection.h"
#include "rendering/gl/RenderSystemGL.h"
#include "rendering/vulkan/CRenderSystemVulkan.h"
#include "windowing/WindowSystemFactory.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"

#include <algorithm>
#include <array>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace
{
class TestConcreteRenderSystemGL final : public CRenderSystemGL
{
protected:
  void SetVSyncImpl(bool) override {}
  void PresentRenderImpl(bool) override {}
};

} // namespace

TEST(TestAppParamParser, CompiledLinuxWaylandBuildAdvertisesVulkanWindowSystem)
{
#if defined(TARGET_LINUX) && defined(HAVE_WAYLAND)
  const auto windowSystems = CCompileInfo::GetAvailableWindowSystems();
  EXPECT_NE(std::find(windowSystems.begin(), windowSystems.end(), "wayland-vulkan"),
            windowSystems.end());
#endif
}

TEST(TestAppParamParser, VulkanWaylandFactoryRegistersAndCreatesExactBackend)
{
  using KODI::WINDOWING::CWindowSystemFactory;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  CWinSystemWaylandVulkan::Register();
  const auto systems = CWindowSystemFactory::GetWindowSystems();
  ASSERT_NE(std::find(systems.begin(), systems.end(), "wayland-vulkan"), systems.end());

  auto windowSystem = CWindowSystemFactory::CreateWindowSystem("wayland-vulkan");
  ASSERT_NE(windowSystem, nullptr);
  EXPECT_EQ(windowSystem->GetName(), "wayland-vulkan");
  ASSERT_NE(windowSystem->GetRenderSystem(), nullptr);
  EXPECT_EQ(windowSystem->GetRenderSystem()->GetRenderBackend(), RenderBackend::VULKAN);
}

TEST(TestAppParamParser, ParsesProcessLocalBackendAndGuiOverrides)
{
  CAppParamParser parser;
  const std::array<const char*, 4> args{"kodi", "--renderer=vulkan", "--decode=vaapi", "--gui=hdr"};
  ASSERT_TRUE(parser.Parse(args.data(), static_cast<int>(args.size()))) << parser.GetParseError();
  const auto params = parser.GetAppParams();
  EXPECT_EQ(params->GetRendererOverride(), StartupRendererOverride::VULKAN);
  EXPECT_EQ(params->GetRendererCommandLineOverride(), StartupRendererOverride::VULKAN);
  EXPECT_EQ(params->GetDecodeOverride(), StartupDecodeOverride::VAAPI);
  EXPECT_EQ(params->GetGuiOverride(), StartupGuiOverride::HDR);
}

TEST(TestAppParamParser, ParsesEverySupportedExactValue)
{
  for (const auto& [arg, expected] : std::array<std::pair<const char*, StartupRendererOverride>, 4>{
           {{"--renderer=auto", StartupRendererOverride::AUTO},
            {"--renderer=gl", StartupRendererOverride::GL},
            {"--renderer=opengl", StartupRendererOverride::GL},
            {"--renderer=vulkan", StartupRendererOverride::VULKAN}}})
  {
    CAppParamParser parser;
    const std::array<const char*, 2> args{"kodi", arg};
    ASSERT_TRUE(parser.Parse(args.data(), static_cast<int>(args.size()))) << parser.GetParseError();
    EXPECT_EQ(parser.GetAppParams()->GetRendererOverride(), expected);
    EXPECT_EQ(parser.GetAppParams()->GetRendererCommandLineOverride(), expected);
  }

  for (const auto& [arg, expected] : std::array<std::pair<const char*, StartupDecodeOverride>, 4>{
           {{"--decode=auto", StartupDecodeOverride::AUTO},
            {"--decode=software", StartupDecodeOverride::SOFTWARE},
            {"--decode=vaapi", StartupDecodeOverride::VAAPI},
            {"--decode=vulkan", StartupDecodeOverride::VULKAN}}})
  {
    CAppParamParser parser;
    const std::array<const char*, 2> args{"kodi", arg};
    ASSERT_TRUE(parser.Parse(args.data(), static_cast<int>(args.size()))) << parser.GetParseError();
    EXPECT_EQ(parser.GetAppParams()->GetDecodeOverride(), expected);
    EXPECT_EQ(parser.GetAppParams()->GetDecodeCommandLineOverride(), expected);
  }

  for (const auto& [arg, expected] : std::array<std::pair<const char*, StartupGuiOverride>, 2>{
           {{"--gui=sdr", StartupGuiOverride::SDR}, {"--gui=hdr", StartupGuiOverride::HDR}}})
  {
    CAppParamParser parser;
    const std::array<const char*, 2> args{"kodi", arg};
    ASSERT_TRUE(parser.Parse(args.data(), static_cast<int>(args.size()))) << parser.GetParseError();
    EXPECT_EQ(parser.GetAppParams()->GetGuiOverride(), expected);
  }
}

TEST(TestAppParamParser, OmissionPreservesAutomaticAndSavedPreferenceDefaults)
{
  CAppParamParser parser;
  const std::array<const char*, 1> args{"kodi"};
  ASSERT_TRUE(parser.Parse(args.data(), static_cast<int>(args.size())));
  EXPECT_EQ(parser.GetAppParams()->GetRendererOverride(), StartupRendererOverride::AUTO);
  EXPECT_FALSE(parser.GetAppParams()->GetRendererCommandLineOverride());
  EXPECT_EQ(parser.GetAppParams()->GetDecodeOverride(), StartupDecodeOverride::AUTO);
  EXPECT_FALSE(parser.GetAppParams()->GetDecodeCommandLineOverride());
  EXPECT_EQ(parser.GetAppParams()->GetGuiOverride(), StartupGuiOverride::UNSPECIFIED);
}

TEST(TestAppParamParser, RejectsUnknownAndIncompleteOverrideValues)
{
  for (const char* arg :
       {"--renderer=foo", "--renderer", "--decode=foo", "--decode", "--gui=pq", "--gui"})
  {
    CAppParamParser parser;
    const std::array<const char*, 2> args{"kodi", arg};
    EXPECT_FALSE(parser.Parse(args.data(), static_cast<int>(args.size()))) << arg;
    EXPECT_FALSE(parser.GetParseError().empty()) << arg;
  }
}

TEST(TestAppParamParser, RendererOverrideSelectsExactExistingBackendWithoutFallback)
{
  const std::vector<std::string> windowSystems{"wayland-vulkan", "wayland"};
  const auto vulkan =
      ResolveRendererWindowSystem(StartupRendererOverride::VULKAN, windowSystems, {});
  ASSERT_TRUE(vulkan.windowing) << vulkan.error;
  EXPECT_EQ(*vulkan.windowing, "wayland-vulkan");

  const auto gl = ResolveRendererWindowSystem(StartupRendererOverride::GL, windowSystems, {});
  ASSERT_TRUE(gl.windowing) << gl.error;
  EXPECT_EQ(*gl.windowing, "wayland");

  const auto conflict =
      ResolveRendererWindowSystem(StartupRendererOverride::VULKAN, windowSystems, "wayland");
  EXPECT_FALSE(conflict.windowing);
  EXPECT_EQ(conflict.error, "renderer conflicts with --windowing");

  const std::vector<std::string> glOnly{"wayland"};
  const auto unavailable = ResolveRendererWindowSystem(StartupRendererOverride::VULKAN, glOnly, {});
  EXPECT_FALSE(unavailable.windowing);
  EXPECT_EQ(unavailable.error, "native Vulkan windowing system is unavailable");
}

TEST(TestAppParamParser, ForcedRendererValidationWaitsForAuthoritativeBackendIdentity)
{
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::VULKAN, RenderBackend::UNKNOWN,
                                    RendererBackendIdentityPhase::BEFORE_WINDOW_INIT),
            RendererBackendValidation::VALIDATION_DEFERRED);
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::VULKAN, RenderBackend::UNKNOWN,
                                    RendererBackendIdentityPhase::WINDOW_SYSTEM_INITIALIZED),
            RendererBackendValidation::VALIDATION_DEFERRED);
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::VULKAN, RenderBackend::VULKAN,
                                    RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED),
            RendererBackendValidation::ACCEPTED);
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::VULKAN, RenderBackend::OPENGL,
                                    RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED),
            RendererBackendValidation::BACKEND_TYPE_MISMATCH);

  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::GL, RenderBackend::UNKNOWN,
                                    RendererBackendIdentityPhase::BEFORE_WINDOW_INIT),
            RendererBackendValidation::VALIDATION_DEFERRED);
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::GL, RenderBackend::UNKNOWN,
                                    RendererBackendIdentityPhase::WINDOW_SYSTEM_INITIALIZED),
            RendererBackendValidation::VALIDATION_DEFERRED);
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::GL, RenderBackend::OPENGL,
                                    RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED),
            RendererBackendValidation::ACCEPTED);
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::GL, RenderBackend::VULKAN,
                                    RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED),
            RendererBackendValidation::BACKEND_TYPE_MISMATCH);

  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::AUTO, RenderBackend::UNKNOWN,
                                    RendererBackendIdentityPhase::BEFORE_WINDOW_INIT),
            RendererBackendValidation::NOT_FORCED);
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::AUTO, RenderBackend::OPENGL,
                                    RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED),
            RendererBackendValidation::NOT_FORCED);
}

TEST(TestAppParamParser, ForcedRendererRejectsMissingAuthoritativeIdentity)
{
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::VULKAN, RenderBackend::UNKNOWN,
                                    RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED),
            RendererBackendValidation::IDENTITY_UNAVAILABLE);
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::GL, RenderBackend::UNKNOWN,
                                    RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED),
            RendererBackendValidation::IDENTITY_UNAVAILABLE);
}

TEST(TestAppParamParser, ConcreteRenderSystemsExposeAuthoritativeBackendIdentity)
{
  KODI::RENDERING::VULKAN::CRenderSystemVulkan vulkan;
  TestConcreteRenderSystemGL gl;

  EXPECT_EQ(vulkan.GetRenderBackend(), RenderBackend::VULKAN);
  EXPECT_EQ(gl.GetRenderBackend(), RenderBackend::OPENGL);

  constexpr auto initialized = RendererBackendIdentityPhase::RENDER_SYSTEM_INITIALIZED;
  EXPECT_EQ(ValidateRendererBackend(StartupRendererOverride::VULKAN, vulkan.GetRenderBackend(),
                                    initialized),
            RendererBackendValidation::ACCEPTED);
  EXPECT_EQ(
      ValidateRendererBackend(StartupRendererOverride::VULKAN, gl.GetRenderBackend(), initialized),
      RendererBackendValidation::BACKEND_TYPE_MISMATCH);
  EXPECT_EQ(
      ValidateRendererBackend(StartupRendererOverride::GL, gl.GetRenderBackend(), initialized),
      RendererBackendValidation::ACCEPTED);
  EXPECT_EQ(
      ValidateRendererBackend(StartupRendererOverride::GL, vulkan.GetRenderBackend(), initialized),
      RendererBackendValidation::BACKEND_TYPE_MISMATCH);
}
