#pragma once

#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "rendering/vulkan/test/VulkanRuntimeGenerationControllerTestAccess.h"

#include <thread>

namespace KODI::WINDOWING::WAYLAND::TEST
{
class WaylandVulkanOutputRealizationTestAccess
{
public:
  static void SetDisplayCapabilityQueryForTesting(
      CWinSystemWaylandVulkan& system,
      const DisplayCapabilityQuery& query)
  {
    system.m_displayCapabilityQueryForTesting = query;
  }

  static bool EstablishOwnerThread(CWinSystemWaylandVulkan& system)
  {
    return system.CheckRuntimeOwnerThread();
  }

  static bool PrepareAndDestroyWindowForTesting(CWinSystemWaylandVulkan& system)
  {
    return system.PrepareWindowSystemDestruction() && system.DestroyWindow();
  }

  static bool InstallCommittedRuntime(
      CWinSystemWaylandVulkan& system,
      std::unique_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeBundle> runtime)
  {
    if (system.m_runtimeController || !runtime)
      return false;
    auto controller = std::make_unique<
        KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController>(system);
    if (!KODI::RENDERING::VULKAN::TEST::VulkanRuntimeGenerationControllerTestAccess::
            InstallCommittedRuntime(*controller, std::move(runtime)))
      return false;
    system.m_runtimeController = std::move(controller);
    return true;
  }

  static std::shared_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeBundle>
  TakeCommittedRuntime(CWinSystemWaylandVulkan& system)
  {
    if (!system.m_runtimeController)
      return {};
    auto runtime = KODI::RENDERING::VULKAN::TEST::
        VulkanRuntimeGenerationControllerTestAccess::TakeCommittedRuntime(
            *system.m_runtimeController);
    system.m_runtimeController.reset();
    return runtime;
  }

  static void CommitOutputActivation(
      CWinSystemWaylandVulkan& system,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime)
  {
    static_cast<void>(system.PublishActiveOutputPreparationFacts(runtime));
  }

  static bool RefreshRequested(const CWinSystemWaylandVulkan& system)
  {
    return system.m_outputEnvironmentRefreshRequested.load(std::memory_order_acquire);
  }

  static bool InstallEnvironmentRecipe(CWinSystemWaylandVulkan& system,
                                      const KODI::VIDEO::OutputEnvironmentSnapshot& environment)
  {
    system.m_runtimeRecipe.outputEnvironment = environment;
    system.m_runtimeController =
        std::make_unique<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController>(system);
    return system.m_runtimeController->SetRecipe(system.m_runtimeRecipe);
  }

  static const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& DesiredRecipe(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipe;
  }

  static bool RecipeUpdatePending(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipeUpdatePending;
  }

  static bool HasVideoRequest(const CWinSystemWaylandVulkan& system)
  {
    return system.m_runtimeRecipe.videoRequest.has_value();
  }

  static void SetVideoRuntimeIntent(CWinSystemWaylandVulkan& system)
  {
    system.m_runtimeRecipe.videoRequest =
        KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleRequest{};
    system.m_runtimeRecipe.outputTransitionCorrelation =
        KODI::VIDEO::OutputTransitionCorrelation{{7}, 9};
  }

  static void ClearVideoRuntimeIntentAfterRendererShutdown(CWinSystemWaylandVulkan& system)
  {
    system.ClearVideoRuntimeIntentAfterRendererShutdown();
  }

  static bool HasRenderManager(const CWinSystemWaylandVulkan& system)
  {
    return system.m_renderManager != nullptr;
  }

  static KODI::RENDERING::VULKAN::VulkanNativeOutputPolicySnapshot CurrentOutputPolicy(
      const CWinSystemWaylandVulkan& system)
  {
    return system.m_outputPolicyAuthority.Current();
  }

  static bool InstallRuntimeRecipeController(CWinSystemWaylandVulkan& system)
  {
    system.m_runtimeRecipe.outputPolicy = system.m_outputPolicyAuthority.Current();
    system.m_runtimeController =
        std::make_unique<KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController>(system);
    return system.m_runtimeController->SetRecipe(system.m_runtimeRecipe);
  }

  static bool ApplyVideoOutputTransition(
      CWinSystemWaylandVulkan& system,
      KODI::VIDEO::OutputTransitionCorrelation correlation,
      const KODI::VIDEO::VideoOutputColorState* output)
  {
    return system.UpdateRuntimeRecipeForVideoOutputTransition(correlation, output);
  }

  static std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput>
  BuildOutputRealizationInput(CWinSystemWaylandVulkan& system,
                              KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime,
                              const WaylandNativeSurfaceSnapshot& snapshot)
  {
    return system.BuildOutputRealizationInput(runtime, snapshot);
  }

  static bool CanPrepareSuccessorWhileActive(
      CWinSystemWaylandVulkan& system,
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& active,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& desired,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot) noexcept
  {
    return system.CanPrepareSuccessorWhileActive(active, desired, snapshot);
  }

};
} // namespace KODI::WINDOWING::WAYLAND::TEST
