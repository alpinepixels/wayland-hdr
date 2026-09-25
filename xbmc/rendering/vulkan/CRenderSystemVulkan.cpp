#include "CRenderSystemVulkan.h"
#include "utils/VulkanDiagnosticControl.h"

#include "VulkanGuiFrameBridge.h"

#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"

#include "guilib/GUIFontTTFVulkan.h"
#include "guilib/GUITextureVulkan.h"

#include <algorithm>
#include <cassert>
#include <limits>
#include <utility>

#include "utils/log.h"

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

std::optional<CRenderSystemVulkan::HostActivationTicket>
CRenderSystemVulkan::PrepareHostActivation(VulkanRuntimeBundle& bundle,
                                           CRenderManager* renderManager) noexcept
{
  if (m_preparedHostActivation || m_state.frameOpen || !bundle.IsPreparedForActivation() ||
      (m_bundle && !m_bundle->IsQuiescent()) ||
      m_nextHostActivationTicket == std::numeric_limits<uint64_t>::max())
    return std::nullopt;

  auto& capabilities = bundle.Capabilities();
  VulkanGuiFrameBridge* bridge{};
  if (bundle.HasNativeGraph())
  {
    auto* gui = bundle.GuiGraph();
    if (!gui)
      return std::nullopt;
    bridge = &gui->Frame();
  }

  if (!bundle.PrepareActivation())
    return std::nullopt;

  try
  {
    PreparedHostActivation prepared;
    prepared.ticket.value = ++m_nextHostActivationTicket;
    prepared.bundle = &bundle;
    prepared.guiBridge = bridge;
    prepared.renderManager = renderManager;
    prepared.rendererContext = bundle.RendererContext();
    prepared.vendor = capabilities.vendor;
    prepared.renderer = capabilities.renderer;
    prepared.version = capabilities.version;
    prepared.versionMajor = static_cast<int>(capabilities.versionMajor);
    prepared.versionMinor = static_cast<int>(capabilities.versionMinor);
    prepared.maxTextureSize = capabilities.maxTextureSize;
    prepared.textureRegistration = CGUITextureVulkan::PrepareRegistration();
    prepared.fontFactory = CGUIFontTTFVulkan::PrepareFactory();
    if (bridge)
      prepared.drawSink = [bridge](const GUITextureDrawItem& item)
      { static_cast<void>(bridge->ConsumeDrawItem(item)); };

    const auto ticket = prepared.ticket;
    m_preparedHostActivation.emplace(std::move(prepared));
    return ticket;
  }
  catch (...)
  {
    bundle.CancelPreparedActivation();
    return std::nullopt;
  }
}

void CRenderSystemVulkan::CommitHostActivation(HostActivationTicket ticket) noexcept
{
  assert(ticket.IsValid() && m_preparedHostActivation &&
         m_preparedHostActivation->ticket.value == ticket.value);
  if (!ticket.IsValid() || !m_preparedHostActivation ||
      m_preparedHostActivation->ticket.value != ticket.value)
    return;

  auto prepared = std::move(*m_preparedHostActivation);
  m_preparedHostActivation.reset();

  CGUITextureVulkan::CommitRegistration(std::move(prepared.textureRegistration));
  CGUIFontTTFVulkan::CommitFactory(std::move(prepared.fontFactory));
  if (prepared.bundle)
    prepared.bundle->CommitPreparedActivation();
  m_bundle = prepared.bundle;
  m_guiBridge = prepared.guiBridge;
  if (m_guiBridge)
    m_guiReconstructionRequested.store(true, std::memory_order_release);
  if (m_guiBridge)
    CGUITextureVulkan::SetDrawSink(std::move(prepared.drawSink));
  else
    CGUITextureVulkan::ClearDrawSink();

  m_RenderVendor = std::move(prepared.vendor);
  m_RenderRenderer = std::move(prepared.renderer);
  m_RenderVersion = std::move(prepared.version);
  m_RenderVersionMajor = prepared.versionMajor;
  m_RenderVersionMinor = prepared.versionMinor;
  m_maxTextureSize = prepared.maxTextureSize;
  m_bRenderCreated = true;
  m_state = {};
  m_state.viewport = CRect(0.0f, 0.0f, static_cast<float>(m_maxTextureSize),
                           static_cast<float>(m_maxTextureSize));
  m_state.scissor = m_state.viewport;
  m_state.scissorEnabled = true;
  m_state.runtimeGeneration = m_bundle->Generation();
  if (prepared.renderManager)
    prepared.renderManager->SetRendererCreationContext(prepared.rendererContext);
}

void CRenderSystemVulkan::CancelHostActivation(HostActivationTicket ticket) noexcept
{
  if (!ticket.IsValid() || !m_preparedHostActivation ||
      m_preparedHostActivation->ticket.value != ticket.value)
    return;
  if (m_preparedHostActivation->bundle)
    m_preparedHostActivation->bundle->CancelPreparedActivation();
  m_preparedHostActivation.reset();
}

bool CRenderSystemVulkan::AttachGuiFrameBridge(VulkanGuiFrameBridge& bridge) noexcept
{
  if (m_guiBridge && m_guiBridge != &bridge)
    return false;
  if (m_guiBridge == &bridge)
    return true;

  m_guiBridge = &bridge;
  m_guiReconstructionRequested.store(true, std::memory_order_release);
  CGUITextureVulkan::SetDrawSink([bridgePtr = &bridge](const GUITextureDrawItem& item) {
    static_cast<void>(bridgePtr->ConsumeDrawItem(item));
  });
  return true;
}

void CRenderSystemVulkan::DetachGuiFrameBridge() noexcept
{
  if (!m_guiBridge)
    return;

  CGUITextureVulkan::ClearDrawSink();
  m_guiBridge = nullptr;
}

void CRenderSystemVulkan::DetachRuntimeBundle() noexcept
{
  DetachGuiFrameBridge();
  m_bundle = nullptr;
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
  if ((m_bundle->IsActive() || m_bundle->IsQuiescent()) && !m_bundle->BeginRetire())
    return false;
  if (m_bundle->State() == VulkanRuntimeState::RETIRING && !m_bundle->FinishRetire())
    return false;
  DetachGuiFrameBridge();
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
  if (m_guiBridge)
    m_guiReconstructionRequested.store(true, std::memory_order_release);
  return true;
}

bool CRenderSystemVulkan::BeginRender()
{
  if (m_bRenderCreated && m_bundle)
    m_bundle->ProgressNativeFrameWork();
  const bool baseReady = m_bRenderCreated && m_bundle && !m_state.frameOpen;
  const bool bundleFrame = baseReady && m_bundle->BeginFrame();
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO,
             "VULKAN-FRAME-DISPATCH VULKAN_BEGIN_RENDER created={} bundle={} frameOpen={} "
             "bundleBegin={}",
             m_bRenderCreated, m_bundle != nullptr, m_state.frameOpen, bundleFrame);
  if (!bundleFrame)
    return false;
  if (!m_guiAdmissionDeferred && m_guiBridge)
  {
    const auto guiStatus = m_guiBridge->BeginFrame();
    if (m_guiBridge->ConsumeFullReconstructionRequest())
      m_guiReconstructionRequested.store(true, std::memory_order_release);
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-FRAME-DISPATCH VULKAN_GUI_BEGIN status={}",
               static_cast<int>(guiStatus));
    if (guiStatus != VulkanGuiFrameStatus::SUCCESS)
    {
      (void)m_bundle->EndFrame();
      return false;
    }
  }
  ++m_state.frameGeneration;
  m_state.runtimeGeneration = m_bundle->Generation();
  m_state.clearRequested = false;
  m_state.frameOpen = true;
  m_GUIElementCount = 0;
  return true;
}

VulkanGuiFrameStatus CRenderSystemVulkan::BeginGuiFrame() noexcept
{
  if (m_guiBridge)
    m_guiBridge->SetAbortEmptyFrame(true);
  const auto status = m_guiBridge ? m_guiBridge->BeginFrame()
                                  : VulkanGuiFrameStatus::INVALID_EXECUTOR;
  if (m_guiBridge && m_guiBridge->ConsumeFullReconstructionRequest())
    m_guiReconstructionRequested.store(true, std::memory_order_release);
  return status;
}

VulkanGuiFrameStatus CRenderSystemVulkan::EndGuiFrame() noexcept
{
  if (!m_guiBridge)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  const auto status = m_guiBridge->EndFrame();
  if (!m_guiBridge->MaterializationComplete())
    m_guiReconstructionRequested.store(true, std::memory_order_release);
  return status;
}

VulkanGuiFrameStatus CRenderSystemVulkan::CancelGuiFrame() noexcept
{
  return m_guiBridge ? m_guiBridge->CancelFrame() : VulkanGuiFrameStatus::INVALID_EXECUTOR;
}

bool CRenderSystemVulkan::EndRender()
{
  if (!m_state.frameOpen || !m_bundle)
    return false;
  if (!m_guiAdmissionDeferred && m_guiBridge)
  {
    const auto status = m_guiBridge->EndFrame();
    if (!m_guiBridge->MaterializationComplete())
      m_guiReconstructionRequested.store(true, std::memory_order_release);
    if (status != VulkanGuiFrameStatus::SUCCESS && status != VulkanGuiFrameStatus::NO_WORK)
      return false;
  }
  if (!m_bundle->EndFrame())
    return false;
  m_state.frameOpen = false;
  m_guiAdmissionDeferred = false;
  return true;
}

void CRenderSystemVulkan::PresentRender(bool rendered, bool videoLayer)
{
  if (m_bundle && m_bRenderCreated)
    m_bundle->Present(rendered, videoLayer);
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
    // CRenderSystem::Project returns screen-space coordinates. GUI traversal
    // stores GenerateAABB() results in CGUIControl::m_renderRegion and compares
    // them with pixel-space scissors. Keep this in physical screen pixels;
    // Vulkan GUI geometry performs its pixel-to-NDC conversion in the shader.
    x += static_cast<float>(m_state.screenWidth) * 0.5F - m_state.camera.x +
         m_state.stereoFactor;
    y += static_cast<float>(m_state.screenHeight) * 0.5F - m_state.camera.y;
  }
  z = std::clamp(z, -1.0f, 1.0f);
}

std::string CRenderSystemVulkan::GetShaderPath(const std::string& filename)
{
  (void)filename;
  return {};
}

} // namespace KODI::RENDERING::VULKAN
