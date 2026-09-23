#include "VulkanRuntimeFrameCoordinator.h"

#include "utils/log.h"

namespace KODI::RENDERING::VULKAN
{
namespace
{
bool SameContext(const GraphicsExecutionContextIdentity& a,
                 const GraphicsExecutionContextIdentity& b) noexcept
{
  return a.IsValid() && a == b;
}

} // namespace

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Advance(
    const VulkanRuntimeFrameInput& input) noexcept
{
  return ProgressAccepted(input);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ProgressAccepted(
    const VulkanRuntimeFrameInput& input) noexcept
{
  if (m_state == VulkanRuntimeFrameCoordinatorStatus::PENDING)
    return Reconcile();
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPLETE)
    return m_state;
  return Start(input);
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Start(
    const VulkanRuntimeFrameInput& input) noexcept
{
  const auto compositionMode = input.compositionMode;
  CLog::Log(LOGDEBUG,
            "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_START mode={} videoGraph={} outputGraph={} "
            "guiState={}",
            static_cast<int>(compositionMode), m_video != nullptr, m_output != nullptr,
            m_gui ? static_cast<int>(m_gui->Frame().State()) : -1);
  if (!m_gui || !m_composition ||
      (compositionMode == VulkanCompositionMode::VIDEO_GUI && !m_video) ||
      (compositionMode == VulkanCompositionMode::VIDEO_GUI &&
       (input.videoPlacement.width == 0 || input.videoPlacement.height == 0)) ||
      (compositionMode == VulkanCompositionMode::VIDEO_GUI &&
       (!m_output || !input.outputTransform.IsValid() || input.outputTransformGeneration == 0 ||
        input.realizationGeneration == 0)))
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  const auto context = m_composition->ExecutionContext();
  if (!SameContext(context, m_gui->ExecutionContext()) ||
      !SameContext(context, m_composition->ExecutionContext()) ||
      (m_video && !SameContext(context, m_video->ExecutionContext())) ||
      (m_output && !SameContext(context, m_output->ExecutionContext())))
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  const auto* current = static_cast<const VulkanCompletedVideoTarget*>(nullptr);
  if (m_video)
  {
    const auto& publication = m_video->Producer().Publication();
    current = publication.Current() ? &*publication.Current() : nullptr;
  }
  if (compositionMode == VulkanCompositionMode::VIDEO_GUI &&
       (!current || !current->IsCurrentFor(context, input.source, current->targetGeneration,
                                          current->imageGeneration)))
  {
    CLog::Log(LOGDEBUG, "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_VIDEO status=unavailable");
    return VulkanRuntimeFrameCoordinatorStatus::VIDEO_UNAVAILABLE;
  }

  auto guiLease = m_gui->Frame().TakeCompletedLease();
  if (!guiLease)
  {
    CLog::Log(LOGDEBUG, "VULKAN-FRAME-DISPATCH FRAME_COORDINATOR_GUI status=unavailable");
    return VulkanRuntimeFrameCoordinatorStatus::GUI_UNAVAILABLE;
  }
  if (!guiLease->IsValid())
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;
  const auto guiView = guiLease->View();
  if (!guiView.IsValid() || guiView.Layout() == VK_IMAGE_LAYOUT_UNDEFINED ||
      guiView.Identity().executionContext != context)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::INVALID_INPUT;

  // VulkanGuiCompletedTargetView is borrowed from guiLease. Snapshot every
  // fact needed by the composition request before transferring the lease.
  const VkImageView guiImageView = guiView.ImageView();
  const VkImageLayout guiLayout = guiView.Layout();
  const auto guiSignalEnvelope = guiView.SignalEnvelope();

  m_input = input;
  m_compositionDescriptor = m_composition->CreateDescriptorSet(
      {compositionMode == VulkanCompositionMode::VIDEO_GUI ? current->consumerImageView
                                                           : VK_NULL_HANDLE,
       guiImageView,
       compositionMode == VulkanCompositionMode::VIDEO_GUI ? current->consumerLayout
                                                           : VK_IMAGE_LAYOUT_UNDEFINED,
       guiLayout, compositionMode});
  if (!m_compositionDescriptor)
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;

  VulkanCompositionFrameInput compositionInput{
      input.source, std::move(*guiLease), m_compositionDescriptor->Binding(), input.videoPlacement,
      VulkanCompositionWorkingMode::SDR_LINEAR_BT709, input.guiColor, input.guiReferenceWhiteIsSdr,
      input.guiPremultipliedAlpha, guiSignalEnvelope, compositionMode};
  const auto compositionResult = m_composition->Executor().Execute(std::move(compositionInput));
  CLog::Log(LOGDEBUG, "VULKAN-FRAME-DISPATCH COMPOSITION_EXECUTE status={}",
            static_cast<int>(compositionResult));
  m_state = compositionResult == VulkanCompositionFrameStatus::SUCCESS
                ? VulkanRuntimeFrameCoordinatorStatus::PENDING
                : VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  if (compositionResult != VulkanCompositionFrameStatus::SUCCESS)
    return m_state;
  return m_state;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::Reconcile() noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::PENDING)
    return m_state;
  if (m_compositionTarget && m_outputDescriptor)
    return ReconcileOutput();
  return ReconcileComposition();
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileComposition() noexcept
{
  if (!m_compositionTarget)
  {
    const auto status = m_composition->Executor().Reconcile();
    if (status == VulkanCompositionFrameStatus::PENDING)
      return m_state;
    if (status != VulkanCompositionFrameStatus::COMPLETE)
    {
      ResetTransient();
      return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
    }
    m_compositionTarget = m_composition->Executor().TakeCompleted();
  }
  if (!m_compositionTarget || !m_compositionTarget->IsValid())
  {
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_FAILED;
  }
  if (!m_output)
  {
    m_state = VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE;
    return m_state;
  }
  if (!m_output->Targets().HasFreeTarget())
  {
    return m_state;
  }
  const auto view = m_compositionTarget->view;
  m_outputDescriptor = m_output->CreateDescriptorSet(
      view.imageView, view.layout, view.identity.targetGeneration);
  if (!m_outputDescriptor)
  {
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  VulkanSdrOutputRequest request{std::move(m_compositionTarget->lease),
                                 view,
                                 m_compositionTarget->signalEnvelope,
                                 m_input.outputTransform,
                                 m_input.outputTransformGeneration,
                                 m_input.realizationGeneration,
                                 m_outputDescriptor->Set()};
  const auto outputResult = m_output->Executor().Execute(std::move(request));
  if (outputResult != VulkanSdrOutputExecutorStatus::SUCCESS)
  {
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  m_state = VulkanRuntimeFrameCoordinatorStatus::PENDING;
  return m_state;
}

VulkanRuntimeFrameCoordinatorStatus VulkanRuntimeFrameCoordinator::ReconcileOutput() noexcept
{
  const auto status = m_output->Executor().Reconcile();
  if (status == VulkanSdrOutputExecutorStatus::PENDING)
    return m_state;
  if (status != VulkanSdrOutputExecutorStatus::COMPLETE)
  {
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  auto completed = m_output->Executor().TakeCompleted();
  if (!completed || !completed->IsValid() ||
      !m_output->Publication().Publish(std::move(*completed)))
  {
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  if (!m_composition->Executor().RearmForNextFrame())
  {
    ResetTransient();
    return m_state = VulkanRuntimeFrameCoordinatorStatus::OUTPUT_FAILED;
  }
  ResetTransient();
  return m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
}

void VulkanRuntimeFrameCoordinator::ResetTransient() noexcept
{
  m_compositionDescriptor.reset();
  m_outputDescriptor.reset();
  m_compositionTarget.reset();
}

std::optional<VulkanCompletedCompositionTarget>
VulkanRuntimeFrameCoordinator::TakeCompletedComposition() noexcept
{
  if (m_state != VulkanRuntimeFrameCoordinatorStatus::COMPOSITION_COMPLETE ||
      !m_compositionTarget)
    return std::nullopt;
  auto result = std::move(m_compositionTarget);
  m_compositionTarget.reset();
  m_compositionDescriptor.reset();
  if (!m_composition->Executor().RearmForNextFrame())
    return std::nullopt;
  m_state = VulkanRuntimeFrameCoordinatorStatus::COMPLETE;
  return result;
}
} // namespace KODI::RENDERING::VULKAN
