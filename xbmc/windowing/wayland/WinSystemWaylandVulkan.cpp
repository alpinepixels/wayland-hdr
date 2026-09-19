#include "WinSystemWaylandVulkan.h"

#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "windowing/WindowSystemFactory.h"

using namespace KODI::RENDERING::VULKAN;

namespace KODI::WINDOWING::WAYLAND
{
void CWinSystemWaylandVulkan::Register()
{
  CWindowSystemFactory::RegisterWindowSystem(CreateWinSystem, "wayland-vulkan");
}

std::unique_ptr<CWinSystemBase> CWinSystemWaylandVulkan::CreateWinSystem()
{
  return std::make_unique<CWinSystemWaylandVulkan>();
}

CWinSystemWaylandVulkan::~CWinSystemWaylandVulkan() noexcept
{
  if (m_runtime)
  {
    DetachRuntimeBundle();
    m_runtime.reset();
  }
}

bool CWinSystemWaylandVulkan::InitWindowSystem()
{
  return CWinSystemWayland::InitWindowSystem();
}

bool CWinSystemWaylandVulkan::DestroyWindowSystem()
{
  if (m_runtime && !CRenderSystemVulkan::DestroyRenderSystem())
    return false;
  DetachRuntimeBundle();
  m_runtime.reset();
  return CWinSystemWayland::DestroyWindowSystem();
}

bool CWinSystemWaylandVulkan::AdmitNativeRuntime(
    const VulkanNativeRuntimeAdmissionFacts& facts, CRenderManager& renderManager) noexcept
{
  if (m_runtime || !GetVulkanNativeSurfaceSnapshot())
    return false;

  auto result = VulkanNativeRuntimeBuilder::Create(facts);
  if (!result.Succeeded() || !result.bundle)
    return false;

  auto runtime = std::move(result.bundle);
  if (!AttachRuntimeBundle(*runtime, renderManager))
    return false;

  m_runtime = std::move(runtime);
  return true;
}
} // namespace KODI::WINDOWING::WAYLAND
