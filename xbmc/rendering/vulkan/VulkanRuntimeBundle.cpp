#include "VulkanRuntimeBundle.h"
#include "VulkanVideoRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"

#include <utility>
#include <memory>

namespace KODI::RENDERING::VULKAN
{

VulkanRuntimeBundle::~VulkanRuntimeBundle()
{
  if (m_native.video)
    m_native.video->Invalidate();
}

VIDEOPLAYER::RendererCreationContext VulkanRuntimeBundle::RendererContext() const noexcept
{
  if (!m_native.video)
    return {};
  return {m_native.video.get(), m_native.video->RuntimeValidityToken()};
}

void VulkanRuntimeBundle::PublishRendererContext(CRenderManager& renderManager) const noexcept
{
  renderManager.SetRendererCreationContext(RendererContext());
}

std::pair<VulkanRuntimeBundle::NativeCreateStatus, std::unique_ptr<VulkanRuntimeBundle>>
VulkanRuntimeBundle::CreateNative(NativeGraphSet graphSet)
{
  if (!graphSet.foundation || !graphSet.wayland || !graphSet.gui || !graphSet.video ||
      !graphSet.composition || !graphSet.output || !graphSet.presentation)
    return {NativeCreateStatus::INVALID_GRAPH, nullptr};
  const auto identity = graphSet.foundation->Device().ExecutionContext();
  if (graphSet.gui->ExecutionContext() != identity || graphSet.video->ExecutionContext() != identity ||
      graphSet.composition->ExecutionContext() != identity || graphSet.output->ExecutionContext() != identity ||
      graphSet.presentation->ExecutionContext() != identity)
    return {NativeCreateStatus::IDENTITY_MISMATCH, nullptr};
  auto bundle = std::unique_ptr<VulkanRuntimeBundle>(new VulkanRuntimeBundle);
  bundle->m_native = std::move(graphSet);
  bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
      *bundle->m_native.gui, *bundle->m_native.video, *bundle->m_native.composition,
      *bundle->m_native.output);
  bundle->m_nativeReady = true;
  VulkanVideoRenderer::Register();
  bundle->m_state = VulkanRuntimeState::READY;
  return {NativeCreateStatus::SUCCESS, std::move(bundle)};
}

VulkanRuntimeBundle::VulkanRuntimeBundle(VulkanRuntimeCapabilities capabilities) noexcept
  : m_capabilities(std::move(capabilities))
{
}

bool VulkanRuntimeBundle::MarkReady(VulkanRuntimeCapabilities capabilities) noexcept
{
  if (m_state != VulkanRuntimeState::UNINITIALIZED &&
      m_state != VulkanRuntimeState::PREPARING)
    return false;
  m_capabilities = std::move(capabilities);
  m_state = VulkanRuntimeState::READY;
  return true;
}

bool VulkanRuntimeBundle::Activate() noexcept
{
  if (m_state != VulkanRuntimeState::READY && m_state != VulkanRuntimeState::ACTIVE)
    return false;
  m_state = VulkanRuntimeState::ACTIVE;
  return true;
}

bool VulkanRuntimeBundle::BeginFrame() noexcept
{
  return IsActive() && (!m_callbacks.begin || m_callbacks.begin(m_callbacks.context));
}

bool VulkanRuntimeBundle::EndFrame() noexcept
{
  return IsActive() && (!m_callbacks.end || m_callbacks.end(m_callbacks.context));
}

void VulkanRuntimeBundle::Present(bool rendered, bool videoLayer) noexcept
{
  if (IsActive() && m_callbacks.present)
    m_callbacks.present(m_callbacks.context, rendered, videoLayer);
}

bool VulkanRuntimeBundle::Reset(int width, int height) noexcept
{
  if (!IsActive() || width <= 0 || height <= 0 ||
      (m_callbacks.reset && !m_callbacks.reset(m_callbacks.context, width, height)))
    return false;
  ++m_generation;
  return true;
}

bool VulkanRuntimeBundle::BeginRetire() noexcept
{
  if (m_state != VulkanRuntimeState::ACTIVE && m_state != VulkanRuntimeState::READY)
    return false;
  m_state = VulkanRuntimeState::RETIRING;
  if (m_native.video)
    m_native.video->Invalidate();
  return true;
}

bool VulkanRuntimeBundle::FinishRetire() noexcept
{
  if (m_state != VulkanRuntimeState::RETIRING)
    return false;
  m_state = VulkanRuntimeState::TERMINAL;
  return true;
}

} // namespace KODI::RENDERING::VULKAN
