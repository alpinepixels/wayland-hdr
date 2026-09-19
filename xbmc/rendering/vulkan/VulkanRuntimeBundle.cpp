#include "VulkanRuntimeBundle.h"
#include "VulkanVideoRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"

#include <utility>
#include <memory>
#include <optional>

namespace KODI::RENDERING::VULKAN
{

const char* VulkanRuntimeOutputRealizationStatusToString(
    VulkanRuntimeOutputRealizationStatus status) noexcept
{
  switch (status)
  {
    case VulkanRuntimeOutputRealizationStatus::SUCCESS: return "SUCCESS";
    case VulkanRuntimeOutputRealizationStatus::INVALID_STATE: return "INVALID_STATE";
    case VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT: return "INVALID_CONTRACT";
    case VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION:
      return "INVALID_PRESENTATION_GENERATION";
    case VulkanRuntimeOutputRealizationStatus::TARGET_PREPARATION_UNAVAILABLE:
      return "TARGET_PREPARATION_UNAVAILABLE";
    case VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED:
      return "WAYLAND_TARGET_FAILED";
    case VulkanRuntimeOutputRealizationStatus::OUTPUT_GRAPH_FAILED:
      return "OUTPUT_GRAPH_FAILED";
    case VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED:
      return "PRESENTATION_GRAPH_FAILED";
  }
  return "UNKNOWN";
}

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
  if (!graphSet.foundation || !graphSet.wayland || !graphSet.gui ||
      !graphSet.composition || ((graphSet.output == nullptr) != (graphSet.presentation == nullptr)))
    return {NativeCreateStatus::INVALID_GRAPH, nullptr};
  const auto identity = graphSet.foundation->Device().ExecutionContext();
  if (graphSet.gui->ExecutionContext() != identity ||
      graphSet.composition->ExecutionContext() != identity ||
      (graphSet.video && graphSet.video->ExecutionContext() != identity) ||
      (graphSet.output && graphSet.output->ExecutionContext() != identity) ||
      (graphSet.presentation && graphSet.presentation->ExecutionContext() != identity))
    return {NativeCreateStatus::IDENTITY_MISMATCH, nullptr};
  auto bundle = std::unique_ptr<VulkanRuntimeBundle>(new VulkanRuntimeBundle);
  bundle->m_native = std::move(graphSet);
  if (bundle->m_native.output && bundle->m_native.video)
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.video, *bundle->m_native.composition,
        *bundle->m_native.output);
  else if (bundle->m_native.output)
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.composition, *bundle->m_native.output);
  else
    bundle->m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *bundle->m_native.gui, *bundle->m_native.composition);
  bundle->m_nativeReady = true;
  VulkanVideoRenderer::Register();
  bundle->m_state = bundle->m_native.output && bundle->m_native.presentation
                        ? VulkanRuntimeState::READY
                        : VulkanRuntimeState::PREPARING;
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

VulkanRuntimeOutputRealizationResult VulkanRuntimeBundle::RealizeOutput(
    const OutputRealizationInput& input) noexcept
{
  VulkanRuntimeOutputRealizationResult result;
  if (!m_nativeReady || m_native.output || !m_native.foundation || !m_native.wayland ||
      !m_native.composition || m_state != VulkanRuntimeState::PREPARING)
    return result;
  if (!input.contract.IsValid())
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_CONTRACT;
    return result;
  }
  if (input.presentationGeneration == 0)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::INVALID_PRESENTATION_GENERATION;
    return result;
  }
  if (!m_native.composition->ObserveTargetPreparation())
  {
    result.status = VulkanRuntimeOutputRealizationStatus::TARGET_PREPARATION_UNAVAILABLE;
    return result;
  }
  result.waylandTargetStatus =
      m_native.wayland->RealizeOutput(input.contract, input.presentationGeneration);
  if (result.waylandTargetStatus != VulkanRuntimeWaylandTargetStatus::SUCCESS)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::WAYLAND_TARGET_FAILED;
    return result;
  }
  VulkanRuntimeSdrOutputGraphInput outputInput{
      *m_native.foundation, *m_native.composition, m_native.wayland->Realization(),
      VkExtent2D{static_cast<uint32_t>(m_native.wayland->Geometry().drawableExtent.Width()),
                 static_cast<uint32_t>(m_native.wayland->Geometry().drawableExtent.Height())},
      m_nextOutputPoolGeneration++, input.outputPipelineApi, input.outputImageApi,
      input.outputOffscreenApi};
  auto outputResult = VulkanRuntimeSdrOutputGraph::Create(outputInput);
  result.outputGraphStatus = outputResult.first;
  if (outputResult.first != VulkanRuntimeSdrOutputGraphStatus::SUCCESS ||
      !outputResult.second)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::OUTPUT_GRAPH_FAILED;
    return result;
  }
  auto output = std::move(outputResult.second);
  VulkanRuntimePresentationGraphInput presentationInput{
      *m_native.foundation, *m_native.wayland, *output};
  auto presentationResult = VulkanRuntimePresentationGraph::Create(presentationInput);
  result.presentationGraphStatus = presentationResult.first;
  if (presentationResult.first != VulkanRuntimePresentationGraphStatus::SUCCESS ||
      !presentationResult.second)
  {
    result.status = VulkanRuntimeOutputRealizationStatus::PRESENTATION_GRAPH_FAILED;
    return result;
  }
  m_native.output = std::move(output);
  m_native.presentation = std::move(presentationResult.second);
  m_outputTransform = input.contract;
  m_outputTransformGeneration = input.contract.generations.renderTargetAdapterGeneration;
  m_realizationGeneration = m_native.wayland->Target().Identity().swapchainGeneration;
  m_presentationTargetIdentity = input.presentationTargetIdentity;
  m_lastPresentedOutput.reset();
  if (m_native.video)
    m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *m_native.gui, *m_native.video, *m_native.composition, *m_native.output);
  else
    m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *m_native.gui, *m_native.composition, *m_native.output);
  m_state = VulkanRuntimeState::READY;
  result.status = VulkanRuntimeOutputRealizationStatus::SUCCESS;
  return result;
}

bool VulkanRuntimeBundle::AttachVideoGraph(
    const VulkanLibplaceboProducerBundleRequest& request) noexcept
{
  if (!m_nativeReady || m_native.video || !m_native.foundation || !m_native.gui ||
      !m_native.composition || (m_state != VulkanRuntimeState::READY &&
                                m_state != VulkanRuntimeState::ACTIVE))
    return false;
  VulkanRuntimeVideoGraphInput graphInput{*m_native.foundation, request};
  auto result = VulkanRuntimeVideoGraph::Create(graphInput);
  if (result.first != VulkanRuntimeVideoGraphStatus::SUCCESS || !result.second)
    return false;
  if (result.second->ExecutionContext() != m_native.foundation->Device().ExecutionContext())
    return false;
  m_native.video = std::move(result.second);
  if (m_native.output)
    m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *m_native.gui, *m_native.video, *m_native.composition, *m_native.output);
  else
    m_frameCoordinator = std::make_unique<VulkanRuntimeFrameCoordinator>(
        *m_native.gui, *m_native.video, *m_native.composition);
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

void VulkanRuntimeBundle::ProgressNativeFrame() noexcept
{
  if (!IsActive() || !m_native.gui || !m_frameCoordinator)
    return;

  static_cast<void>(m_native.gui->Frame().Poll());

  VulkanRuntimeFrameInput input;
  input.guiColor = {KODI::VIDEO::GuiColorModel::RGB,
                    KODI::VIDEO::GuiColorPrimaries::BT709,
                    KODI::VIDEO::GuiColorTransfer::LINEAR,
                    KODI::VIDEO::GuiColorDomainQualification::QUALIFIED};
  input.guiReferenceWhiteIsSdr = true;
  input.guiPremultipliedAlpha = true;
  input.outputTransform = m_outputTransform;
  input.outputTransformGeneration = m_outputTransformGeneration;
  input.realizationGeneration = m_realizationGeneration;
  input.compositionMode = VulkanCompositionMode::GUI_ONLY;

  if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::PENDING)
    static_cast<void>(m_frameCoordinator->Reconcile());
  else if (m_frameCoordinator->State() == VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    static_cast<void>(m_frameCoordinator->Advance(input));

  if (!m_native.presentation || !m_native.output || !m_native.wayland ||
      !m_native.output->Publication().Current())
    return;

  auto& presentation = m_native.presentation->Coordinator();
  if (presentation.IsPending())
    static_cast<void>(presentation.Reconcile());
  if (presentation.IsPending())
    return;

  const auto& output = *m_native.output->Publication().Current();
  if (m_lastPresentedOutput && *m_lastPresentedOutput == output.view.handle)
    return;

  const auto& targetIdentity = m_native.wayland->Target().Identity();
  VulkanSdrWaylandPresentationRequest request;
  request.publication = &m_native.output->Publication();
  request.targetIdentity = m_presentationTargetIdentity;
  request.targetGeneration = {targetIdentity.presentationGeneration};
  request.geometry = m_native.wayland->Geometry();
  request.surfaceIdentity = targetIdentity.surface;
  request.drawableGeneration = targetIdentity.drawable;
  request.realization = m_native.wayland->Realization();
  request.executionContext = m_native.foundation->Device().ExecutionContext();
  request.realizationGeneration = m_realizationGeneration;
  request.semaphoreIndex = 0;
  const auto receipt = presentation.Present(request);
  if (receipt.result == VulkanSdrWaylandPresentationResult::PRESENTED ||
      receipt.result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL)
    m_lastPresentedOutput = output.view.handle;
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
