#pragma once

#include "VulkanRuntimeSdrOutputGraph.h"
#include "VulkanSdrWaylandPresentationCoordinator.h"
#include "rendering/vulkan/wayland/VulkanRuntimeWaylandTarget.h"

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimePresentationGraphStatus { SUCCESS, INVALID_INPUT };
struct VulkanRuntimePresentationGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanRuntimeWaylandTarget& wayland;
  VulkanRuntimeSdrOutputGraph& output;
  VulkanWaylandPresentationNativeApi presentationApi{};
};
class VulkanRuntimePresentationGraph final
{
public:
  VulkanRuntimePresentationGraph(const VulkanRuntimePresentationGraph&) = delete;
  VulkanRuntimePresentationGraph& operator=(const VulkanRuntimePresentationGraph&) = delete;
  ~VulkanRuntimePresentationGraph() = default;
  [[nodiscard]] static std::pair<VulkanRuntimePresentationGraphStatus,
                                 std::unique_ptr<VulkanRuntimePresentationGraph>>
  Create(const VulkanRuntimePresentationGraphInput& input);
  [[nodiscard]] VulkanSdrWaylandPresentationCoordinator& Coordinator() noexcept { return *m_coordinator; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept { return m_identity; }
  void SetCommandOrigin(VulkanCommandOrigin origin) noexcept
  {
    if (m_coordinator)
      m_coordinator->SetCommandOrigin(origin);
  }
private:
  VulkanRuntimePresentationGraph(VulkanRuntimeFoundation& foundation,
                                 VulkanRuntimeWaylandTarget& wayland,
                                 VulkanRuntimeSdrOutputGraph& output,
                                 VulkanQueueCoordinate queue,
                                 VulkanWaylandPresentationNativeApi api,
                                 GraphicsExecutionContextIdentity identity) noexcept
    : m_foundation(&foundation), m_wayland(&wayland), m_output(&output), m_identity(identity)
  {
    m_coordinator = std::make_unique<VulkanSdrWaylandPresentationCoordinator>(
        wayland.Target(), foundation.Commands(), foundation.Completion(),
        foundation.Device().QueueAuthority(), queue, identity, api);
  }
  VulkanRuntimeFoundation* m_foundation{};
  VulkanRuntimeWaylandTarget* m_wayland{};
  VulkanRuntimeSdrOutputGraph* m_output{};
  std::unique_ptr<VulkanSdrWaylandPresentationCoordinator> m_coordinator;
  GraphicsExecutionContextIdentity m_identity;
};
} // namespace KODI::RENDERING::VULKAN
