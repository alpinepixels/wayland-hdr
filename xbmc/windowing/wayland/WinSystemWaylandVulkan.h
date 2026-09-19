#pragma once

#include "rendering/vulkan/CRenderSystemVulkan.h"
#include "rendering/vulkan/VulkanNativeRuntimeBuilder.h"
#include "windowing/wayland/WinSystemWayland.h"

#include <memory>
#include <cstdint>

class CRenderManager;

namespace KODI::WINDOWING::WAYLAND
{
//! Native Vulkan Wayland candidate. Runtime admission is explicit: the
//! candidate is never active until a complete graph bundle is attached.
class CWinSystemWaylandVulkan final : public CWinSystemWayland,
                                      public KODI::RENDERING::VULKAN::CRenderSystemVulkan
{
public:
  using CWinSystemWayland::Register;
  static void Register();
  static std::unique_ptr<CWinSystemBase> CreateWinSystem();

  CWinSystemWaylandVulkan() = default;
  ~CWinSystemWaylandVulkan() noexcept override;

  const std::string GetName() override { return "wayland-vulkan"; }
  CRenderSystemBase* GetRenderSystem() override { return this; }

  bool InitWindowSystem() override;
  bool InitRenderSystem() override;
  bool DestroyWindowSystem() override;

  [[nodiscard]] bool AdmitNativeRuntime(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeAdmissionFacts& facts,
      CRenderManager& renderManager) noexcept;
  [[nodiscard]] bool AdmitNativeCore(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeAdmissionFacts& facts) noexcept;
  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeOutputRealizationResult
  RealizeNativeOutput(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput& input) noexcept;
  [[nodiscard]] bool AdmitNativeVideo(
      const KODI::RENDERING::VULKAN::VulkanLibplaceboProducerBundleRequest& request,
      CRenderManager& renderManager) noexcept;

  [[nodiscard]] KODI::RENDERING::VULKAN::VulkanRuntimeBundle* RuntimeBundle() const noexcept
  {
    return m_runtime.get();
  }

private:
  void SetContextSize(CSizeInt size) override { m_contextSize = size; }

  std::unique_ptr<KODI::RENDERING::VULKAN::VulkanRuntimeBundle> m_runtime;
  CSizeInt m_contextSize;
  uint64_t m_guiTargetGeneration{1};
  uint64_t m_guiPoolGeneration{1};
  uint64_t m_compositionPoolGeneration{1};
};
} // namespace KODI::WINDOWING::WAYLAND
