#pragma once

#include "VulkanLibplaceboProducerBundle.h"
#include "VulkanRuntimeFoundation.h"

#include <memory>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
enum class VulkanRuntimeVideoGraphStatus
{
  SUCCESS,
  INVALID_INPUT,
  PRODUCER_FAILED,
};

struct VulkanRuntimeVideoGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanLibplaceboProducerBundleRequest request;
};

class VulkanRuntimeVideoGraph final
{
public:
  VulkanRuntimeVideoGraph(const VulkanRuntimeVideoGraph&) = delete;
  VulkanRuntimeVideoGraph& operator=(const VulkanRuntimeVideoGraph&) = delete;
  ~VulkanRuntimeVideoGraph() = default;

  [[nodiscard]] static std::pair<VulkanRuntimeVideoGraphStatus,
                                 std::unique_ptr<VulkanRuntimeVideoGraph>>
  Create(const VulkanRuntimeVideoGraphInput& input);

  [[nodiscard]] VulkanLibplaceboProducerBundle& Producer() noexcept { return *m_producer; }
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }

private:
  VulkanRuntimeVideoGraph(VulkanRuntimeFoundation& foundation,
                          std::unique_ptr<VulkanLibplaceboProducerBundle> producer,
                          GraphicsExecutionContextIdentity identity) noexcept
    : m_foundation(&foundation), m_producer(std::move(producer)), m_identity(identity)
  {
  }

  VulkanRuntimeFoundation* m_foundation{};
  std::unique_ptr<VulkanLibplaceboProducerBundle> m_producer;
  GraphicsExecutionContextIdentity m_identity;
};
} // namespace KODI::RENDERING::VULKAN
