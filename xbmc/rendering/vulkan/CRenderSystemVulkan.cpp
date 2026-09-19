#include "CRenderSystemVulkan.h"

#include "VulkanGuiFrameBridge.h"

#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"

#include "guilib/GUIFontTTFVulkan.h"
#include "guilib/GUITextureVulkan.h"

#include <algorithm>

namespace KODI::RENDERING::VULKAN
{

bool CRenderSystemVulkan::AttachRuntimeBundle(VulkanRuntimeBundle& bundle) noexcept
{
  if (m_bundle && m_bundle != &bundle)
    return false;
  m_bundle = &bundle;
  if (bundle.HasNativeGraph() && bundle.GuiGraph() && !AttachGuiFrameBridge(bundle.GuiGraph()->Frame()))
  {
    m_bundle = nullptr;
    return false;
  }
  const auto& caps = bundle.Capabilities();
  m_RenderVendor = caps.vendor;
  m_RenderRenderer = caps.renderer;
  m_RenderVersion = caps.version;
  m_RenderVersionMajor = static_cast<int>(caps.versionMajor);
  m_RenderVersionMinor = static_cast<int>(caps.versionMinor);
  m_maxTextureSize = caps.maxTextureSize;
  return true;
}

bool CRenderSystemVulkan::AttachRuntimeBundle(VulkanRuntimeBundle& bundle,
                                              CRenderManager& renderManager) noexcept
{
  if (!AttachRuntimeBundle(bundle))
    return false;
  bundle.PublishRendererContext(renderManager);
  return true;
}

bool CRenderSystemVulkan::AttachGuiFrameBridge(VulkanGuiFrameBridge& bridge) noexcept
{
  if (m_guiBridge && m_guiBridge != &bridge)
    return false;
  m_guiBridge = &bridge;
  return true;
}

bool CRenderSystemVulkan::InitRenderSystem()
{
  if (!m_bundle || !m_bundle->IsReady() || !m_bundle->Activate())
    return false;
  const auto& caps = m_bundle->Capabilities();
  m_RenderVendor = caps.vendor;
  m_RenderRenderer = caps.renderer;
  m_RenderVersion = caps.version;
  m_RenderVersionMajor = static_cast<int>(caps.versionMajor);
  m_RenderVersionMinor = static_cast<int>(caps.versionMinor);
  m_maxTextureSize = caps.maxTextureSize;
  m_bRenderCreated = true;
  m_state = {};
  m_state.viewport = CRect(0.0f, 0.0f, static_cast<float>(m_maxTextureSize),
                           static_cast<float>(m_maxTextureSize));
  m_state.scissor = m_state.viewport;
  m_state.scissorEnabled = true;
  m_state.runtimeGeneration = m_bundle->Generation();
  CGUITextureVulkan::Register();
  CGUIFontTTFVulkan::Register();
  return true;
}

bool CRenderSystemVulkan::DestroyRenderSystem()
{
  if (!m_bRenderCreated)
    return true;
  if (m_state.frameOpen || !m_bundle)
    return false;
  if (m_bundle->IsActive() && !m_bundle->BeginRetire())
    return false;
  if (m_bundle->State() == VulkanRuntimeState::RETIRING && !m_bundle->FinishRetire())
    return false;
  m_bRenderCreated = false;
  m_state = {};
  return true;
}

bool CRenderSystemVulkan::ResetRenderSystem(int width, int height)
{
  if (!m_bRenderCreated || !m_bundle || !m_bundle->Reset(width, height))
    return false;
  m_state.viewport = CRect(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));
  m_state.scissor = m_state.viewport;
  m_state.runtimeGeneration = m_bundle->Generation();
  return true;
}

bool CRenderSystemVulkan::BeginRender()
{
  if (!m_bRenderCreated || !m_bundle || m_state.frameOpen || !m_bundle->BeginFrame())
    return false;
  if (m_guiBridge && m_guiBridge->BeginFrame() != VulkanGuiFrameStatus::SUCCESS)
  {
    (void)m_bundle->EndFrame();
    return false;
  }
  ++m_state.frameGeneration;
  m_state.runtimeGeneration = m_bundle->Generation();
  m_state.clearRequested = false;
  m_state.frameOpen = true;
  m_GUIElementCount = 0;
  return true;
}

bool CRenderSystemVulkan::EndRender()
{
  if (!m_state.frameOpen || !m_bundle)
    return false;
  if (m_guiBridge && m_guiBridge->EndFrame() != VulkanGuiFrameStatus::SUCCESS)
    return false;
  if (!m_bundle->EndFrame())
    return false;
  m_state.frameOpen = false;
  return true;
}

void CRenderSystemVulkan::PresentRender(bool rendered, bool videoLayer)
{
  if (m_guiBridge)
    (void)m_guiBridge->Poll();
  if (m_bundle && m_bRenderCreated)
  {
    m_bundle->Present(rendered, videoLayer);
    if (auto* coordinator = m_bundle->FrameCoordinator())
      (void)coordinator->Reconcile();
  }
}

void CRenderSystemVulkan::InvalidateColorBuffer()
{
  m_state.clearRequested = true;
}

bool CRenderSystemVulkan::ClearBuffers(KODI::UTILS::COLOR::Color color)
{
  if (!m_bRenderCreated)
    return false;
  m_state.clearColor = color;
  m_state.clearRequested = true;
  return true;
}

bool CRenderSystemVulkan::IsExtSupported(const char* extension) const
{
  (void)extension;
  return false;
}

void CRenderSystemVulkan::SetViewPort(const CRect& viewPort)
{
  m_state.viewport = viewPort;
}

void CRenderSystemVulkan::GetViewPort(CRect& viewPort)
{
  viewPort = m_state.viewport;
}

void CRenderSystemVulkan::RestoreViewPort()
{
  m_state.viewport = m_savedState.viewport;
}

bool CRenderSystemVulkan::ScissorsCanEffectClipping()
{
  return true;
}

CRect CRenderSystemVulkan::ClipRectToScissorRect(const CRect& rect)
{
  CRect result = rect;
  result.Intersect(m_state.viewport);
  if (m_state.scissorEnabled)
    result.Intersect(m_state.scissor);
  return result;
}

void CRenderSystemVulkan::SetScissors(const CRect& rect)
{
  m_state.scissor = rect;
  m_state.scissorEnabled = true;
}

void CRenderSystemVulkan::ResetScissors()
{
  m_state.scissor = m_state.viewport;
  m_state.scissorEnabled = false;
}

void CRenderSystemVulkan::SetDepthCulling(DepthCulling culling)
{
  (void)culling;
  m_state.depthCulling = DepthCulling::OFF;
}

void CRenderSystemVulkan::CaptureStateBlock()
{
  m_savedState = m_state;
}

void CRenderSystemVulkan::ApplyStateBlock()
{
  const bool frameOpen = m_state.frameOpen;
  m_state = m_savedState;
  m_state.frameOpen = frameOpen;
}

void CRenderSystemVulkan::SetCameraPosition(const CPoint& camera,
                                            int screenWidth,
                                            int screenHeight,
                                            float stereoFactor)
{
  m_state.camera = camera;
  m_state.screenWidth = screenWidth;
  m_state.screenHeight = screenHeight;
  m_state.stereoFactor = stereoFactor;
}

bool CRenderSystemVulkan::SupportsNPOT(bool dxt) const
{
  return !dxt;
}

bool CRenderSystemVulkan::SupportsStereo(RenderStereoMode mode) const
{
  return mode == RenderStereoMode::OFF || mode == RenderStereoMode::MONO;
}

void CRenderSystemVulkan::Project(float& x, float& y, float& z)
{
  if (m_state.screenWidth > 0 && m_state.screenHeight > 0)
  {
    x = (x - m_state.camera.x) / static_cast<float>(m_state.screenWidth);
    y = (y - m_state.camera.y) / static_cast<float>(m_state.screenHeight);
  }
  z = std::clamp(z, -1.0f, 1.0f);
}

std::string CRenderSystemVulkan::GetShaderPath(const std::string& filename)
{
  (void)filename;
  return {};
}

} // namespace KODI::RENDERING::VULKAN
