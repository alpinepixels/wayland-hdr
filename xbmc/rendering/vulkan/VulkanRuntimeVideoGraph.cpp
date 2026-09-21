#include "VulkanRuntimeVideoGraph.h"

#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/SoftwareFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufExportAdapter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboDmaBufImporter.h"

namespace
{
class VulkanRuntimeVideoContextObserver final
  : public KODI::RENDERING::IGraphicsExecutionContextObserver
{
public:
  explicit VulkanRuntimeVideoContextObserver(
      KODI::RENDERING::GraphicsExecutionContextIdentity identity)
    : m_identity(identity)
  {
  }

  [[nodiscard]] KODI::RENDERING::GraphicsExecutionContextObservation Observe() const override
  {
    return {m_identity, m_identity.IsValid()};
  }

private:
  KODI::RENDERING::GraphicsExecutionContextIdentity m_identity;
};
} // namespace

namespace KODI::RENDERING::VULKAN
{
KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* VulkanRuntimeVideoGraph::ImporterFor(
    KODI::VIDEO::VideoSourceLayoutKind layout) noexcept
{
  switch (layout)
  {
    case KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES:
      return m_softwareImporter.get();
    case KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES:
      return m_vaapiImporter.get();
    case KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE:
    case KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN:
      return nullptr;
  }
  return nullptr;
}

KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult VulkanRuntimeVideoGraph::Submit(
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
    const KODI::VIDEO::VideoColorRenderRequest& color,
    uint32_t width,
    uint32_t height) noexcept
{
  if (!m_acceptingNewWork.load(std::memory_order_acquire))
  {
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::RETRY_LATER;
    return result;
  }
  auto* importer = ImporterFor(picture.sourceColorState.layout.kind);
  if (importer == nullptr)
  {
    KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult result;
    result.status = KODI::VIDEO::LIBPLACEBO::LibplaceboOperationStatus::UNSUPPORTED_SOURCE_RESOURCE;
    return result;
  }
  return m_producer->ExecuteProduction(picture, execution, field, color, *importer, width, height);
}

std::pair<VulkanRuntimeVideoGraphStatus, std::unique_ptr<VulkanRuntimeVideoGraph>>
VulkanRuntimeVideoGraph::Create(const VulkanRuntimeVideoGraphInput& input)
{
  if (!input.foundation.HasDevice() || input.foundation.Device().Get() == VK_NULL_HANDLE)
    return {VulkanRuntimeVideoGraphStatus::INVALID_INPUT, nullptr};

  auto request = input.request;
  request.device = &input.foundation.Device();
  request.completion = &input.foundation.Completion();
  auto result = VulkanLibplaceboProducerBundle::Create(request);
  if (!result.Succeeded())
    return {VulkanRuntimeVideoGraphStatus::PRODUCER_FAILED, nullptr};

  const auto identity = input.foundation.Device().ExecutionContext();
  auto contextObserver = std::make_unique<VulkanRuntimeVideoContextObserver>(identity);
  auto vaapiExporter = std::make_unique<KODI::VIDEO::LIBPLACEBO::CVaapiDmaBufExportAdapter>();
  auto softwareImporter = std::make_unique<KODI::VIDEO::LIBPLACEBO::CSoftwareFrameImporter>(2);
  const auto backend = result.bundle->Backend().Snapshot();
  auto vaapiImporter = std::make_unique<KODI::VIDEO::LIBPLACEBO::CVaapiDmaBufFrameImporter>(
      result.bundle->Backend(), result.bundle->Backend(), *vaapiExporter,
      std::make_unique<KODI::VIDEO::LIBPLACEBO::CVulkanLibplaceboDmaBufImporter>(
          backend.gpu, identity, result.bundle->Backend().DeviceDomain(),
          backend.capabilities.dmaBufTextureImport),
      *contextObserver);

  return {VulkanRuntimeVideoGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimeVideoGraph>(new VulkanRuntimeVideoGraph(
              input.foundation, std::move(result.bundle), std::move(contextObserver),
              std::move(softwareImporter), std::move(vaapiImporter), std::move(vaapiExporter),
              identity))};
}
} // namespace KODI::RENDERING::VULKAN
