#pragma once

#include "VulkanLibplaceboProducerBundle.h"
#include "VulkanRuntimeFoundation.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.h"
#include "rendering/GraphicsExecutionContext.h"

#include <memory>
#include <atomic>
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
  [[nodiscard]] std::shared_ptr<std::atomic_bool> RuntimeValidityToken() const noexcept
  {
    return m_runtimeValid;
  }
  void SetAcceptingNewWork(bool accepting) noexcept
  {
    m_acceptingNewWork.store(accepting, std::memory_order_release);
  }
  void Invalidate() noexcept
  {
    if (m_runtimeValid)
      m_runtimeValid->store(false, std::memory_order_release);
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* ImporterFor(
      KODI::VIDEO::VideoSourceLayoutKind layout) noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult Submit(
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::VideoColorRenderRequest& color,
      uint32_t width,
      uint32_t height) noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept
  {
    return m_producer && m_producer->Publication().HasOutstandingReadOwnership();
  }

private:
  VulkanRuntimeVideoGraph(VulkanRuntimeFoundation& foundation,
                          std::unique_ptr<VulkanLibplaceboProducerBundle> producer,
                          std::unique_ptr<KODI::RENDERING::IGraphicsExecutionContextObserver>
                              contextObserver,
                          std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter>
                              softwareImporter,
                          std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter>
                              vaapiImporter,
                          std::unique_ptr<KODI::VIDEO::LIBPLACEBO::IVaapiDmaBufExportAdapter>
                              vaapiExporter,
                          GraphicsExecutionContextIdentity identity) noexcept
    : m_foundation(&foundation),
      m_producer(std::move(producer)),
      m_contextObserver(std::move(contextObserver)),
      m_softwareImporter(std::move(softwareImporter)),
      m_vaapiImporter(std::move(vaapiImporter)),
      m_vaapiExporter(std::move(vaapiExporter)),
      m_identity(identity)
  {
  }

  VulkanRuntimeFoundation* m_foundation{};
  std::unique_ptr<VulkanLibplaceboProducerBundle> m_producer;
  std::unique_ptr<KODI::RENDERING::IGraphicsExecutionContextObserver> m_contextObserver;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> m_softwareImporter;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> m_vaapiImporter;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::IVaapiDmaBufExportAdapter> m_vaapiExporter;
  GraphicsExecutionContextIdentity m_identity;
  std::shared_ptr<std::atomic_bool> m_runtimeValid{std::make_shared<std::atomic_bool>(true)};
  std::atomic_bool m_acceptingNewWork{true};
};
} // namespace KODI::RENDERING::VULKAN
