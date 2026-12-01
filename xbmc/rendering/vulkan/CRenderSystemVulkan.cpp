#include "CRenderSystemVulkan.h"

#include "VulkanGuiFrameBridge.h"
#include "cores/VideoPlayer/VideoRenderers/OverlayRendererVulkan.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "guilib/GUIFontTTFVulkan.h"
#include "guilib/GUITextureVulkan.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <cassert>
#include <limits>
#include <utility>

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
  if (m_maxTextureSize != caps.maxTextureSize)
    CLog::Log(LOGINFO, "Vulkan: Maximum texture size: {}", caps.maxTextureSize);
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
    // Subtitles and the debug OSD are GUI producers too: draw them through
    // the same Vulkan GUI path instead of the compiled-in GL overlay backend.
    prepared.overlayFactory = OVERLAY::PrepareVulkanOverlayFactory();
    if (bridge)
      prepared.drawSink = [this, bridge](const GUITextureDrawItem& item)
      { SubmitGuiTextureDrawItem(item, *bridge); };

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
  OVERLAY::COverlay::RegisterFactory(std::move(prepared.overlayFactory));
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
  if (m_maxTextureSize != prepared.maxTextureSize)
    CLog::Log(LOGINFO, "Vulkan: Maximum texture size: {}", prepared.maxTextureSize);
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
  CGUITextureVulkan::SetDrawSink([this, bridgePtr = &bridge](const GUITextureDrawItem& item) {
    SubmitGuiTextureDrawItem(item, *bridgePtr);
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
  if (m_maxTextureSize != caps.maxTextureSize)
    CLog::Log(LOGINFO, "Vulkan: Maximum texture size: {}", caps.maxTextureSize);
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
    m_bundle->ProgressNativeFrameWork(VulkanNativeProgressOrigin::RENDERER_BEGIN);
  return BeginRenderScope();
}

bool CRenderSystemVulkan::BeginOwnerGuiRecording()
{
  if (!m_bRenderCreated || !m_bundle || !m_bundle->IsActive() || m_state.frameOpen ||
      !m_guiBridge || ShouldSuppressGuiRendering() || !m_guiBridge->HasDefinedContent())
    return false;

  // Only the producer's own texture, target and completion obligations belong here.
  // Initial materialization, output composition and WSI retain their existing consumers.
  const auto status = m_guiBridge->Poll();
  const auto state = m_guiBridge->State();
  if (status == VulkanGuiConsumerStatus::FAILED || status == VulkanGuiConsumerStatus::CONTAINED ||
      (state != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE &&
       state != VulkanGuiFrameExecutorState::READY))
    return false;

  SetGuiAdmissionDeferred(true);
  if (BeginRenderScope())
    return true;
  SetGuiAdmissionDeferred(false);
  return false;
}

bool CRenderSystemVulkan::BeginRenderScope()
{
  m_guiFrameSuppressed = ShouldSuppressGuiRendering();
  RecordGuiSuppressionTransition(m_guiFrameSuppressed);
  const bool baseReady = m_bRenderCreated && m_bundle && !m_state.frameOpen;
  const bool bundleFrame = baseReady && m_bundle->BeginFrame();
  KODI_VIDEO_DIAGNOSTIC_LOGF(
      LOGINFO,
      "VULKAN-FRAME-DISPATCH VULKAN_BEGIN_RENDER created={} bundle={} frameOpen={} "
      "bundleBegin={}",
      m_bRenderCreated, m_bundle != nullptr, m_state.frameOpen, bundleFrame);
  if (!bundleFrame)
    return false;
  if (!m_guiFrameSuppressed && !m_guiAdmissionDeferred && m_guiBridge)
  {
    const auto guiStatus = m_guiBridge->BeginFrame();
    if (m_guiBridge->ConsumeFullReconstructionRequest())
      m_guiReconstructionRequested.store(true, std::memory_order_release);
    KODI_VIDEO_DIAGNOSTIC_LOGF(LOGINFO, "VULKAN-FRAME-DISPATCH VULKAN_GUI_BEGIN status={}",
                               static_cast<int>(guiStatus));
    if (guiStatus != VulkanGuiFrameStatus::SUCCESS || !FlushPendingGuiClear())
    {
      if (guiStatus == VulkanGuiFrameStatus::SUCCESS)
        (void)m_guiBridge->CancelFrame();
      (void)m_bundle->EndFrame();
      return false;
    }
  }
  ++m_state.frameGeneration;
  m_state.runtimeGeneration = m_bundle->Generation();
  m_state.frameOpen = true;
  m_GUIElementCount = 0;
  return true;
}

VulkanGuiFrameStatus CRenderSystemVulkan::BeginGuiFrame() noexcept
{
  if (ShouldSuppressGuiRendering())
    return VulkanGuiFrameStatus::NO_WORK;
  if (m_guiBridge)
    m_guiBridge->SetAbortEmptyFrame(true);
  const auto status = m_guiBridge ? m_guiBridge->BeginFrame()
                                  : VulkanGuiFrameStatus::INVALID_EXECUTOR;
  if (m_guiBridge && m_guiBridge->ConsumeFullReconstructionRequest())
    m_guiReconstructionRequested.store(true, std::memory_order_release);
  if (status == VulkanGuiFrameStatus::SUCCESS && !FlushPendingGuiClear())
  {
    (void)m_guiBridge->CancelFrame();
    return VulkanGuiFrameStatus::DRAW_FAILED;
  }
  return status;
}

VulkanGuiFrameStatus CRenderSystemVulkan::EndGuiFrame() noexcept
{
  if (ShouldSuppressGuiRendering())
    return VulkanGuiFrameStatus::NO_WORK;
  if (!m_guiBridge)
    return VulkanGuiFrameStatus::INVALID_EXECUTOR;
  const auto status = m_guiBridge->EndFrame();
  // The window manager consumed publication demand when recording began.
  // A failed producer must return that obligation, even when the outer render
  // scope closes successfully. GPU completion still owns actual publication.
  if (!m_guiBridge->MaterializationComplete() ||
      (status != VulkanGuiFrameStatus::SUCCESS && status != VulkanGuiFrameStatus::NO_WORK))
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
  if (!m_guiFrameSuppressed && !m_guiAdmissionDeferred && m_guiBridge)
  {
    const auto status = m_guiBridge->EndFrame();
    if (!m_guiBridge->MaterializationComplete() ||
        status == VulkanGuiFrameStatus::DEPENDENCY_REVOKED)
      m_guiReconstructionRequested.store(true, std::memory_order_release);
    if (status != VulkanGuiFrameStatus::SUCCESS && status != VulkanGuiFrameStatus::NO_WORK &&
        status != VulkanGuiFrameStatus::DEPENDENCY_REVOKED)
      return false;
  }
  if (!m_bundle->EndFrame())
    return false;
  m_state.frameOpen = false;
  m_guiFrameSuppressed = false;
  m_guiAdmissionDeferred = false;
  return true;
}

bool CRenderSystemVulkan::ShouldSuppressGuiRendering() const noexcept
{
  return m_bundle && m_bundle->IsVideoOnlyDiagnosticActive();
}

void CRenderSystemVulkan::RecordGuiSuppressionTransition(bool suppressed) noexcept
{
  if (m_videoOnlyGuiSuppressionRecorded == suppressed)
    return;
  m_videoOnlyGuiSuppressionRecorded = suppressed;
  if (m_bundle && m_bundle->Foundation())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::VIDEO_DIAGNOSTIC,
        KODI::UTILS::FlightEvent::STATE, suppressed ? 1 : 0, 2,
        {m_bundle->Generation(), m_bundle->OwnerInstanceIdentity().value});
  }
}

void CRenderSystemVulkan::SubmitGuiTextureDrawItem(const GUITextureDrawItem& item,
                                                   VulkanGuiFrameBridge& bridge) noexcept
{
  if (ShouldSuppressGuiRendering())
  {
    RecordGuiSuppressionTransition(true);
    return;
  }
  static_cast<void>(bridge.ConsumeDrawItem(item));
}

void CRenderSystemVulkan::PresentRender(bool rendered, bool videoLayer)
{
  if (m_bundle && m_bRenderCreated)
    m_bundle->Present(rendered, videoLayer);
}

bool CRenderSystemVulkan::FlushPendingGuiClear() noexcept
{
  if (!m_state.clearRequested)
    return true;
  if (!m_guiBridge || m_guiBridge->State() != VulkanGuiFrameExecutorState::RECORDING)
    return false;
  auto clearColor = static_cast<uint32_t>(m_state.clearColor);
  // WindowManager clears the active window before drawing it. Ordinary windows
  // use an opaque background color, while a VIDEO_GUI composition needs the
  // untouched part of this target to reveal the separately composed video.
  // Apply the policy when the queued clear is recorded, so deferred GUI work
  // uses the composition mode current at the point of use.
  const bool videoExpected = m_bundle && m_bundle->IsVideoFrameExpected();
  if (videoExpected)
    clearColor &= 0x00ffffff;
  if (m_guiBridge->RecordClear(clearColor, m_bundle && !videoExpected) !=
      VulkanGuiFrameStatus::SUCCESS)
    return false;
  m_state.clearRequested = false;
  return true;
}

bool CRenderSystemVulkan::RecordGuiSubtitleContent(uint64_t epoch, uint64_t revision) noexcept
{
  if (!m_state.frameOpen || !m_guiBridge || ShouldSuppressGuiRendering())
    return false;

  // Failed consumer materialisation must revoke the recording witness too.
  if (m_state.clearRequested || !m_guiBridge->MaterializationComplete())
    epoch = 0;
  return m_guiBridge->RecordSubtitleContent({epoch, revision});
}

bool CRenderSystemVulkan::HasCurrentGuiSubtitleContent(uint64_t epoch,
                                                        uint64_t revision) const noexcept
{
  if (!m_bRenderCreated || !m_bundle || !m_bundle->IsActive() ||
      !m_bundle->HasNativeGraph() || !m_bundle->IsVideoFrameExpected() ||
      m_state.runtimeGeneration != m_bundle->Generation() ||
      m_preparedHostActivation || ShouldSuppressGuiRendering())
    return false;

  // Owner-side maintenance observes completed content between render frames.
  // Unlike recording or reuse admission, this query neither acquires a target
  // nor authorizes a submission. Pending host reconstruction still vetoes
  // maintenance; the open-frame caller handles those requests separately.
  if (!m_state.frameOpen &&
      (m_state.clearRequested || m_guiReconstructionRequested.load(std::memory_order_acquire)))
    return false;

  auto* gui = m_bundle->GuiGraph();
  return gui && &gui->Frame() == m_guiBridge &&
         gui->Targets().HasCurrentSubtitleContent({epoch, revision});
}

bool CRenderSystemVulkan::CanReuseCurrentGuiPublication() const noexcept
{
  return CanReuseCurrentGuiPublicationForMode(true);
}

bool CRenderSystemVulkan::CanReuseCurrentGuiOnlyPublication() const noexcept
{
  return CanReuseCurrentGuiPublicationForMode(false);
}

bool CRenderSystemVulkan::CanReuseCurrentGuiPublicationForMode(
    bool videoExpected) const noexcept
{
  if (!m_bRenderCreated || !m_bundle || !m_guiBridge ||
      !m_bundle->IsActive() || !m_bundle->HasNativeGraph() ||
      m_bundle->IsVideoFrameExpected() != videoExpected ||
      !m_state.frameOpen || !m_guiAdmissionDeferred ||
      m_state.runtimeGeneration != m_bundle->Generation() ||
      m_preparedHostActivation || m_guiFrameSuppressed ||
      ShouldSuppressGuiRendering() || m_state.clearRequested ||
      m_guiReconstructionRequested.load(std::memory_order_acquire))
    return false;

  auto* gui = m_bundle->GuiGraph();
  if (!gui || &gui->Frame() != m_guiBridge || !m_guiBridge->MaterializationComplete())
    return false;

  // An accepted producer can be pending while the pool still has readable
  // completed predecessor content. Skipping another producer does not acquire
  // a lease or authorize composition of the pending target. The exact content
  // identity and consumer acquisition remain independently qualified by the pool.
  const auto producerState = m_guiBridge->State();
  if (producerState != VulkanGuiFrameExecutorState::TARGET_UNAVAILABLE &&
      producerState != VulkanGuiFrameExecutorState::FRAME_PENDING)
    return false;

  // Existing composition readers do not prevent reuse. No completed readable
  // publication, a revoked reconstruction witness or a mismatched mode still
  // fails closed.
  return gui->Targets().CurrentContentIdentity().has_value() &&
         (videoExpected || gui->Targets().HasQualifiedGuiOnlyContent());
}

bool CRenderSystemVulkan::HasRecordedGuiClear() const noexcept
{
  return m_guiBridge && m_guiBridge->State() == VulkanGuiFrameExecutorState::RECORDING &&
         m_guiBridge->HasRecordedClear();
}

void CRenderSystemVulkan::InvalidateColorBuffer()
{
  m_state.clearColor = 0;
  m_state.clearRequested = true;
  if (m_guiBridge && m_guiBridge->State() == VulkanGuiFrameExecutorState::RECORDING)
    (void)FlushPendingGuiClear();
}

bool CRenderSystemVulkan::ClearBuffers(KODI::UTILS::COLOR::Color color)
{
  if (!m_bRenderCreated)
    return false;
  m_state.clearColor = color;
  m_state.clearRequested = true;
  // A clear requested before admission is held for the next legitimate GUI
  // transaction, not applied to a target without owner authority.
  return !m_guiBridge || m_guiBridge->State() != VulkanGuiFrameExecutorState::RECORDING ||
         FlushPendingGuiClear();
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
