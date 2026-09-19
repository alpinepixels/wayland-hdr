#include "WinSystemWaylandVulkan.h"

#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "WaylandGraphicsDeviceFeedback.h"
#include "utils/log.h"
#include "windowing/WindowSystemFactory.h"

using namespace KODI::RENDERING::VULKAN;

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
const char* ToString(VulkanNativeRuntimeBuilderStatus status) noexcept
{
  switch (status)
  {
    case VulkanNativeRuntimeBuilderStatus::SUCCESS: return "success";
    case VulkanNativeRuntimeBuilderStatus::INVALID_ADMISSION_FACTS: return "invalid_admission_facts";
    case VulkanNativeRuntimeBuilderStatus::FOUNDATION_FAILED: return "foundation_failed";
    case VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED: return "wayland_target_failed";
    case VulkanNativeRuntimeBuilderStatus::GUI_GRAPH_FAILED: return "gui_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::VIDEO_GRAPH_FAILED: return "video_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::COMPOSITION_GRAPH_FAILED: return "composition_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::OUTPUT_GRAPH_FAILED: return "output_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::PRESENTATION_GRAPH_FAILED: return "presentation_graph_failed";
    case VulkanNativeRuntimeBuilderStatus::BUNDLE_FAILED: return "bundle_failed";
  }
  return "unknown";
}

std::optional<VulkanNativeRuntimeAdmissionFacts> BuildNativeCoreAdmissionFacts(
    const WaylandNativeSurfaceSnapshot& snapshot,
    uint64_t guiTargetGeneration,
    uint64_t guiPoolGeneration,
    uint64_t compositionPoolGeneration)
{
  if (!snapshot.IsValid() || !snapshot.geometry.drawableGeneration)
    return std::nullopt;
  VulkanNativeRuntimeAdmissionFacts facts;
  facts.foundation.instanceApi = SystemVulkanNativeApi();
  facts.foundation.deviceApi = SystemVulkanDeviceNativeApi();
  facts.foundation.expectedIdentity = snapshot.graphicsDeviceIdentity;
  facts.foundation.display = snapshot.display;
  facts.foundation.commandCapacity = 32;
  facts.surface = snapshot.surface;
  facts.surfaceIdentity = snapshot.surfaceIdentity;
  facts.drawableGeneration = *snapshot.geometry.drawableGeneration;
  facts.geometry = snapshot.geometry;
  facts.guiExtent = {static_cast<uint32_t>(snapshot.geometry.drawableExtent.Width()),
                     static_cast<uint32_t>(snapshot.geometry.drawableExtent.Height())};
  facts.guiTargetGeneration = guiTargetGeneration;
  facts.guiPoolGeneration = guiPoolGeneration;
  facts.compositionPoolGeneration = compositionPoolGeneration;
  return facts;
}
} // namespace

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

bool CWinSystemWaylandVulkan::InitRenderSystem()
{
  if (!m_runtime)
  {
    const auto snapshot = GetVulkanNativeSurfaceSnapshot();
    if (!snapshot)
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN core admission failed: surface snapshot invalid");
      return false;
    }
    CLog::Log(LOGINFO, "WAYLAND-VULKAN core admission begin");
    if (snapshot->graphicsDeviceIdentity)
    {
      CLog::Log(LOGINFO, "WAYLAND-VULKAN expected physical identity: {} generation={}",
                FormatGraphicsPhysicalDeviceIdentity(*snapshot->graphicsDeviceIdentity),
                snapshot->graphicsDeviceGeneration);
    }
    else
    {
      CLog::Log(LOGINFO,
                "WAYLAND graphics-device feedback unavailable; Vulkan admission has no expected physical identity");
    }
    const auto facts = BuildNativeCoreAdmissionFacts(*snapshot, m_guiTargetGeneration,
                                                      m_guiPoolGeneration,
                                                      m_compositionPoolGeneration);
    if (!facts)
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN core admission failed: invalid core facts");
      return false;
    }
    if (!AdmitNativeCore(*facts))
    {
      CLog::Log(LOGERROR, "WAYLAND-VULKAN core admission failed");
      return false;
    }
    CLog::Log(LOGINFO, "WAYLAND-VULKAN core admitted");
  }
  if (!CRenderSystemVulkan::InitRenderSystem())
  {
    CLog::Log(LOGERROR, "WAYLAND-VULKAN render-system activation failed");
    return false;
  }
  CLog::Log(LOGINFO, "WAYLAND-VULKAN render-system active");
  return true;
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
  {
    if (result.status == VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED)
      CLog::Log(LOGERROR, "WAYLAND-VULKAN wayland target failed: {}",
                VulkanRuntimeWaylandTargetStatusToString(result.waylandTargetStatus));
    else
      CLog::Log(LOGERROR, "WAYLAND-VULKAN full admission failed: {}", ToString(result.status));
    return false;
  }

  auto runtime = std::move(result.bundle);
  if (!AttachRuntimeBundle(*runtime, renderManager))
    return false;

  m_runtime = std::move(runtime);
  return true;
}

bool CWinSystemWaylandVulkan::AdmitNativeCore(
    const VulkanNativeRuntimeAdmissionFacts& facts) noexcept
{
  if (m_runtime || !GetVulkanNativeSurfaceSnapshot())
    return false;
  auto result = VulkanNativeRuntimeBuilder::CreateCore(facts);
  if (!result.Succeeded() || !result.bundle)
  {
    if (result.status == VulkanNativeRuntimeBuilderStatus::WAYLAND_TARGET_FAILED)
      CLog::Log(LOGERROR, "WAYLAND-VULKAN wayland target failed: {}",
                VulkanRuntimeWaylandTargetStatusToString(result.waylandTargetStatus));
    else
      CLog::Log(LOGERROR, "WAYLAND-VULKAN core admission failed: {}", ToString(result.status));
    return false;
  }
  auto runtime = std::move(result.bundle);
  if (!AttachRuntimeBundle(*runtime))
    return false;
  m_runtime = std::move(runtime);
  return true;
}

bool CWinSystemWaylandVulkan::RealizeNativeOutput(
    const VulkanRuntimeBundle::OutputRealizationInput& input) noexcept
{
  return m_runtime && m_runtime->RealizeOutput(input);
}

bool CWinSystemWaylandVulkan::AdmitNativeVideo(
    const VulkanLibplaceboProducerBundleRequest& request, CRenderManager& renderManager) noexcept
{
  if (!m_runtime || !m_runtime->AttachVideoGraph(request))
    return false;
  m_runtime->PublishRendererContext(renderManager);
  return true;
}
} // namespace KODI::WINDOWING::WAYLAND
