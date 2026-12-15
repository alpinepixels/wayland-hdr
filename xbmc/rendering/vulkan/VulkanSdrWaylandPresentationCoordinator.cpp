#include "VulkanSdrWaylandPresentationCoordinator.h"

#include "VulkanFusedOutputPrimitive.h"

#include "utils/FlightRecorder.h"

#include <cstdint>

namespace KODI::RENDERING::VULKAN
{
namespace
{
// Diagnostic classifications only. They never gate or alter coordinator progression.
uint16_t SdrNextEdge(VulkanSdrPresentationBlocker blocker) noexcept
{
  switch (blocker)
  {
    case VulkanSdrPresentationBlocker::NONE: return 1; // accepted native/presentation progression
    case VulkanSdrPresentationBlocker::NO_PUBLICATION: return 2; // producer publishes output
    case VulkanSdrPresentationBlocker::EXECUTOR_PENDING:
    case VulkanSdrPresentationBlocker::COMPLETION_PENDING: return 3; // completion observation
    case VulkanSdrPresentationBlocker::ACQUIRE_PENDING:
    case VulkanSdrPresentationBlocker::ACQUIRE_NOT_READY:
    case VulkanSdrPresentationBlocker::ACQUIRE_TIMEOUT: return 4; // next exact acquire observation
    case VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_PENDING: return 5; // present-release fence
    case VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_READY: return 6; // owner retries retained image
    default: return 7; // new owner opportunity with exact request revalidation
  }
}

bool SdrNextEdgeAsync(VulkanSdrPresentationBlocker blocker) noexcept
{
  return blocker == VulkanSdrPresentationBlocker::EXECUTOR_PENDING ||
         blocker == VulkanSdrPresentationBlocker::COMPLETION_PENDING ||
         blocker == VulkanSdrPresentationBlocker::ACQUIRE_PENDING ||
         blocker == VulkanSdrPresentationBlocker::ACQUIRE_NOT_READY ||
         blocker == VulkanSdrPresentationBlocker::ACQUIRE_TIMEOUT ||
         blocker == VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_PENDING;
}
}

bool IsVulkanSdrPresentationCompatible(
    const VulkanWaylandOutputRealization& realization,
    VkFormat completedOutputFormat,
    VkFormat swapchainFormat) noexcept
{
  return realization.sdrPixelTransfer == VulkanSdrPixelTransfer::BT1886 &&
         realization.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
         realization.primaries == KODI::VIDEO::OutputColorPrimaries::BT709 &&
         realization.transfer == KODI::VIDEO::OutputColorTransfer::SDR &&
         KodiOwnedVulkanWaylandColorSpace(realization.wsiColorAuthority) ==
             realization.colorSpace &&
         IsVulkanSdrOutputTargetFormat(realization.format) &&
         completedOutputFormat == realization.format &&
         swapchainFormat == VK_FORMAT_B8G8R8A8_UNORM &&
         swapchainFormat == realization.format;
}

bool MatchesVulkanLinearSdrPresentationDescription(
    const VulkanWaylandOutputRealization& realization,
    VkFormat outputFormat,
    VkFormat swapchainFormat,
    float referenceWhiteNits,
    const KODI::VIDEO::PresentationTargetIdentity& target,
    const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& ticket,
    const KODI::WINDOWING::WAYLAND::WaylandCandidateImageDescriptionSnapshot& description) noexcept
{
  using namespace KODI::WINDOWING::WAYLAND;
  const auto& identity = description.identity;
  return realization.IsLinearSdrStorage() && outputFormat == realization.format &&
         swapchainFormat == realization.format && target.IsValid() && identity.IsValid() &&
         target.output.surfaceEncoding == realization.surfaceEncoding &&
         target.output.primaries == realization.primaries &&
         target.output.transfer == realization.transfer && target.output.range == realization.range &&
         target.output.targetEncoding == KODI::VIDEO::OutputEncoding::SDR_BT709 &&
         identity.surface == target.surface && identity.drawable == target.drawable &&
         (!ticket || (ticket->IsValid() && ticket->presentationTargetIdentity == target &&
                      ticket->runtimeOwnerIdentity == identity.runtimeCandidate.value &&
                      ticket->runtimeGeneration == identity.runtimeGeneration &&
                      identity.outputPolicy == KODI::VIDEO::OutputPolicyGenerationIdentity{
                          ticket->outputPolicyAuthorityIdentity, ticket->outputPolicyGeneration})) &&
         referenceWhiteNits == realization.sdrReferenceWhiteNits &&
         description.parameters && description.parameters->IsLinearSdrDescription() &&
         description.parameters->MatchesLinearSdrReferenceWhite(referenceWhiteNits) &&
         description.createStatus == WaylandImageDescriptionPreparationCreateStatus::CREATED &&
         description.preparedResourceGeneration != 0 && description.physicalCompletionCount == 0 &&
         description.state == WaylandCandidateImageDescriptionState::READY &&
         description.attachmentState == WaylandCandidateImageDescriptionAttachmentState::MARSHALLED;
}

VulkanSdrWaylandPresentationCoordinator::VulkanSdrWaylandPresentationCoordinator(
    VulkanWaylandPresentationTarget& target,
    VulkanCommandPool& commandPool,
    VulkanCompletionAuthority& completion,
    VulkanQueueAuthority& queueAuthority,
    VulkanQueueCoordinate presentQueue,
    GraphicsExecutionContextIdentity identity,
    VulkanWaylandPresentationNativeApi api) noexcept
  : m_target(&target),
    m_commandPool(&commandPool),
    m_completion(&completion),
    m_queueAuthority(&queueAuthority),
    m_presentQueue(presentQueue),
    m_identity(identity),
    m_api(api)
{
}

bool VulkanSdrWaylandPresentationCoordinator::ValidateRequest(
    const VulkanSdrWaylandPresentationRequest& request,
    VulkanSdrPresentationBlocker& blocker) const noexcept
{
  const auto reject = [this, &request, &blocker](VulkanSdrPresentationBlocker reason) noexcept {
    blocker = reason;
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      const auto* output = request.publication && request.publication->Current()
                               ? &*request.publication->Current()
                               : nullptr;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(reason), 303,
          {request.diagnosticOpportunityIdentity, static_cast<uint64_t>(reason),
           request.targetGeneration.value,
           m_target ? m_target->Identity().presentationGeneration : 0,
           request.surfaceIdentity.generation,
           m_target ? m_target->Identity().surface.generation : 0,
           request.drawableGeneration.value,
           m_target ? m_target->Identity().drawable.value : 0,
           request.executionContext.contextGeneration, m_identity.contextGeneration,
           output ? output->outputTransformGeneration : 0,
           output ? static_cast<uint64_t>(output->IsValid()) : 0});
      const auto* swapchain = m_target ? m_target->Swapchain() : nullptr;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(reason), 314,
          {request.diagnosticOpportunityIdentity, static_cast<uint64_t>(reason),
           request.targetGeneration.value,
           m_target ? m_target->Identity().presentationGeneration : 0,
           request.surfaceIdentity.generation,
           m_target ? m_target->Identity().surface.generation : 0,
           request.drawableGeneration.value,
           m_target ? m_target->Identity().drawable.value : 0,
           request.executionContext.contextGeneration, m_identity.contextGeneration,
           request.realizationGeneration, output ? output->realizationGeneration : 0});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(reason), 315,
          {request.diagnosticOpportunityIdentity, static_cast<uint64_t>(reason),
           static_cast<uint64_t>(request.geometry.drawableExtent.Width()),
           static_cast<uint64_t>(request.geometry.drawableExtent.Height()),
           swapchain ? swapchain->Extent().width : 0,
           swapchain ? swapchain->Extent().height : 0,
           static_cast<uint64_t>(request.realization.format),
           output ? static_cast<uint64_t>(output->view.format) : 0,
           swapchain ? static_cast<uint64_t>(swapchain->Format()) : 0,
           output ? output->outputTransformGeneration : 0,
           output ? static_cast<uint64_t>(output->IsValid()) : 0,
           request.targetIdentity.drawable.value});
    }
    return false;
  };
  if (!m_target)
    return reject(VulkanSdrPresentationBlocker::TARGET_OBJECT_MISSING);
  if (!m_commandPool)
    return reject(VulkanSdrPresentationBlocker::COMMAND_POOL_MISSING);
  if (!m_completion)
    return reject(VulkanSdrPresentationBlocker::COMPLETION_AUTHORITY_MISSING);
  if (!m_queueAuthority)
    return reject(VulkanSdrPresentationBlocker::QUEUE_AUTHORITY_MISSING);
  if (!request.publication)
    return reject(VulkanSdrPresentationBlocker::PUBLICATION_POINTER_MISSING);
  if (!request.targetIdentity.IsValid())
    return reject(VulkanSdrPresentationBlocker::TARGET_IDENTITY_INVALID);
  if (!request.targetGeneration.IsValid())
    return reject(VulkanSdrPresentationBlocker::TARGET_GENERATION_INVALID);
  if (!request.geometry.IsValid())
    return reject(VulkanSdrPresentationBlocker::GEOMETRY_INVALID);
  if (!request.surfaceIdentity.IsValid())
    return reject(VulkanSdrPresentationBlocker::SURFACE_IDENTITY_INVALID);
  if (!request.drawableGeneration.IsValid())
    return reject(VulkanSdrPresentationBlocker::DRAWABLE_GENERATION_INVALID);
  if (request.realization.format == VK_FORMAT_UNDEFINED)
    return reject(VulkanSdrPresentationBlocker::REALIZATION_FORMAT_INVALID);
  if (!request.realization.channelDepth)
    return reject(VulkanSdrPresentationBlocker::REALIZATION_DEPTH_INVALID);
  if (!request.realization.executionContext.IsValid())
    return reject(VulkanSdrPresentationBlocker::REALIZATION_EXECUTION_CONTEXT_INVALID);
  if (!request.executionContext.IsValid())
    return reject(VulkanSdrPresentationBlocker::REQUEST_EXECUTION_CONTEXT_INVALID);
  if (!request.realizationGeneration)
    return reject(VulkanSdrPresentationBlocker::REALIZATION_GENERATION_INVALID);
  if (!m_target->IsReady())
    return reject(VulkanSdrPresentationBlocker::TARGET_NOT_READY);
  if (request.executionContext != m_identity)
    return reject(VulkanSdrPresentationBlocker::EXECUTION_CONTEXT_MISMATCH);
  if (m_completion->ExecutionContext() != m_identity)
    return reject(VulkanSdrPresentationBlocker::COMPLETION_CONTEXT_MISMATCH);
  if (m_queueAuthority->ExecutionContext() != m_identity)
    return reject(VulkanSdrPresentationBlocker::QUEUE_CONTEXT_MISMATCH);

  const auto& native = m_target->Identity();
  if (native.executionContext != request.executionContext)
    return reject(VulkanSdrPresentationBlocker::EXECUTION_CONTEXT_MISMATCH);
  if (native.surface != request.surfaceIdentity ||
      request.targetIdentity.surface.generation != request.surfaceIdentity.generation)
    return reject(VulkanSdrPresentationBlocker::NATIVE_SURFACE_MISMATCH);
  if (native.drawable != request.drawableGeneration ||
      request.targetIdentity.drawable.value != request.drawableGeneration.value)
    return reject(VulkanSdrPresentationBlocker::NATIVE_DRAWABLE_MISMATCH);
  if (native.presentationGeneration != request.targetGeneration.value)
    return reject(VulkanSdrPresentationBlocker::PRESENTATION_GENERATION_MISMATCH);
  if (native.swapchainGeneration != m_target->Swapchain()->Generation())
    return reject(VulkanSdrPresentationBlocker::SWAPCHAIN_GENERATION_MISMATCH);
  if (request.geometry != m_target->Geometry())
    return reject(VulkanSdrPresentationBlocker::GEOMETRY_MISMATCH);
  if (request.geometry.drawableExtent.Width() !=
          static_cast<int>(m_target->Swapchain()->Extent().width) ||
      request.geometry.drawableExtent.Height() !=
          static_cast<int>(m_target->Swapchain()->Extent().height))
    return reject(VulkanSdrPresentationBlocker::EXTENT_MISMATCH);
  if (request.realization.executionContext != request.executionContext ||
      request.realization.executionContext.contextGeneration !=
          request.executionContext.contextGeneration)
    return reject(VulkanSdrPresentationBlocker::REALIZATION_CONTEXT_MISMATCH);
  if (!request.publication->Current())
    return reject(VulkanSdrPresentationBlocker::NO_PUBLICATION);
  const auto& output = *request.publication->Current();
  if (output.executionContext != request.executionContext)
    return reject(VulkanSdrPresentationBlocker::OUTPUT_EXECUTION_MISMATCH);
  if (output.realizationGeneration != request.realizationGeneration)
    return reject(VulkanSdrPresentationBlocker::OUTPUT_REALIZATION_GENERATION_MISMATCH);
  if (!output.IsValid())
    return reject(VulkanSdrPresentationBlocker::OUTPUT_INVALID);
  const bool linear = request.realization.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR;
  const bool compatible = linear
      ? request.linearDescription && request.beforeNativePresent &&
            request.targetIdentity.surface == native.surface &&
            request.targetIdentity.drawable == native.drawable &&
            request.realizationGeneration == native.swapchainGeneration &&
            (!output.workTicket ||
             (output.workTicket->presentationTargetGeneration == request.targetGeneration.value &&
              output.workTicket->executionContextGeneration == request.executionContext.contextGeneration)) &&
            MatchesVulkanLinearSdrPresentationDescription(
                request.realization, output.view.format, m_target->Swapchain()->Format(),
                output.linearReferenceWhiteNits, request.targetIdentity, output.workTicket,
                request.linearDescription->GetSnapshot())
      : !request.linearDescription && IsVulkanSdrPresentationCompatible(
            request.realization, output.view.format, m_target->Swapchain()->Format());
  if (output.sdrPixelTransfer != request.realization.sdrPixelTransfer || !compatible)
    return reject(VulkanSdrPresentationBlocker::SDR_COMPATIBILITY_MISMATCH);

  blocker = VulkanSdrPresentationBlocker::NONE;
  if (KODI::UTILS::FlightRecorderIsEnabled())
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE, 0, 303,
        {request.diagnosticOpportunityIdentity, 0, request.targetGeneration.value,
         native.presentationGeneration, request.surfaceIdentity.generation,
         native.surface.generation, request.drawableGeneration.value, native.drawable.value,
         request.executionContext.contextGeneration, m_identity.contextGeneration,
         output.outputTransformGeneration, static_cast<uint64_t>(output.IsValid())});
  return true;
}

bool VulkanSdrWaylandPresentationCoordinator::LinearDescriptionCurrent() const noexcept
{
  if (!m_linearDescriptionAttempt)
    return false;
  const auto& attempt = *m_linearDescriptionAttempt;
  const auto owner = attempt.owner.lock();
  if (!owner || !attempt.publication || !attempt.publication->Current() || !m_target ||
      !m_target->IsReady() || m_target->Identity().surface != attempt.target.surface ||
      m_target->Identity().drawable != attempt.target.drawable ||
      m_target->Identity().presentationGeneration != attempt.presentationGeneration ||
      m_target->Identity().swapchainGeneration != attempt.realizationGeneration ||
      m_target->Identity().executionContext != attempt.realization.executionContext ||
      m_target->Swapchain()->Format() != attempt.swapchainFormat)
    return false;
  const auto& current = *attempt.publication->Current();
  const auto snapshot = owner->GetSnapshot();
  return snapshot.identity == attempt.descriptionIdentity &&
         snapshot.preparedResourceGeneration == attempt.resourceGeneration && current.IsValid() &&
         current.view.handle == attempt.handle &&
         current.outputTransformGeneration == attempt.transformGeneration &&
         current.realizationGeneration == attempt.realizationGeneration &&
         current.workTicket == attempt.ticket &&
         current.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR &&
         MatchesVulkanLinearSdrPresentationDescription(
             attempt.realization, current.view.format, attempt.swapchainFormat,
             current.linearReferenceWhiteNits, attempt.target, attempt.ticket, snapshot);
}

VulkanSdrWaylandPresentationReceipt
VulkanSdrWaylandPresentationCoordinator::MakeReceipt(
    VulkanSdrWaylandPresentationResult result) const noexcept
{
  auto receipt = m_lastReceipt;
  receipt.result = result;
  receipt.diagnosticOpportunityIdentity = m_lastDiagnosticOpportunityIdentity;
  receipt.successorRequested = result == VulkanSdrWaylandPresentationResult::SUBOPTIMAL ||
                              result == VulkanSdrWaylandPresentationResult::OUT_OF_DATE ||
                              result == VulkanSdrWaylandPresentationResult::SURFACE_LOST;
  return receipt;
}

VulkanSdrWaylandPresentationReceipt VulkanSdrWaylandPresentationCoordinator::Present(
    const VulkanSdrWaylandPresentationRequest& request) noexcept
{
  m_lastDiagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
  m_lastReceipt.diagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
  const bool executorExistedBefore = m_executor != nullptr;
  const bool executorPendingBefore = m_executor && m_executor->IsPending();
  const bool waitingReleaseBefore = m_executor && m_executor->IsWaitingForPresentRelease();
  const auto executorStateBefore = m_executor ? m_executor->Status()
                                               : VulkanWaylandPresentationStatus::COMPLETE;
  bool executeCalled{};
  std::optional<VulkanWaylandPresentOperation> nativePresentOperation;
  const auto finish = [this, &request, executorExistedBefore, executorPendingBefore,
                       waitingReleaseBefore, executorStateBefore, &executeCalled,
                       &nativePresentOperation](VulkanSdrWaylandPresentationReceipt receipt,
                                               VulkanSdrPresentationBlocker blocker) noexcept {
    receipt.diagnosticBlocker = blocker;
    receipt.diagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
    receipt.nativePresentOperation = nativePresentOperation;
    if (KODI::UTILS::FlightRecorderIsEnabled())
    {
      const auto acquired = m_executor ? m_executor->AcquiredImage()
                                       : executeCalled ? receipt.acquiredImage
                                                       : VulkanWaylandAcquiredImage{};
      const bool attempted = receipt.nativeSubmitAttempted;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(blocker), 298,
          {request.diagnosticOpportunityIdentity,
           static_cast<uint64_t>(receipt.result),
           static_cast<uint64_t>(receipt.executorStatus),
           static_cast<uint64_t>(receipt.executorInvalidInput),
           executorExistedBefore, executorPendingBefore, waitingReleaseBefore,
           acquired.index, acquired.imageGeneration,
           m_executor && m_executor->IsPending(),
           executeCalled && attempted,
           executeCalled ? static_cast<uint32_t>(receipt.nativeSubmitResult) : 0});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(receipt.executorStatus), 310,
          {request.diagnosticOpportunityIdentity,
           static_cast<uint64_t>(executorStateBefore),
           static_cast<uint64_t>(receipt.executorStatus), receipt.executorStatusValid,
           static_cast<uint64_t>(receipt.executorInvalidInput), acquired.index,
           acquired.imageGeneration, receipt.applicationCompletion.timelineValue,
           static_cast<uint64_t>(reinterpret_cast<uintptr_t>(acquired.acquireSemaphore)),
           static_cast<uint64_t>(reinterpret_cast<uintptr_t>(acquired.acquireFence)),
           attempted, static_cast<uint32_t>(receipt.nativeSubmitResult)});
      const uint64_t dependencyToken = m_executor
                                          ? m_executor->CompletionToken().timelineValue
                                          : receipt.applicationCompletion.timelineValue;
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(blocker), 342,
          {request.diagnosticOpportunityIdentity, 1, static_cast<uint64_t>(blocker),
           static_cast<uint64_t>(VulkanSdrPresentationBlocker::NONE),
           static_cast<uint64_t>(blocker), static_cast<uint64_t>(executorStateBefore),
           m_executor ? static_cast<uint64_t>(m_executor->Status())
                      : static_cast<uint64_t>(VulkanWaylandPresentationStatus::COMPLETE),
           executorPendingBefore, m_executor && m_executor->IsPending(), dependencyToken,
           SdrNextEdge(blocker), static_cast<uint64_t>(SdrNextEdgeAsync(blocker))});
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(blocker), 299,
          {request.diagnosticOpportunityIdentity,
           request.publication && request.publication->Current()
               ? request.publication->Current()->outputTransformGeneration : 0,
           request.publication && request.publication->Current()
               ? request.publication->Current()->view.handle.poolGeneration : 0,
           request.publication && request.publication->Current()
               ? request.publication->Current()->view.handle.slot : 0,
           request.publication && request.publication->Current()
               ? request.publication->Current()->view.handle.slotGeneration : 0,
           request.publication && request.publication->Current()
               ? request.publication->Current()->view.handle.targetGeneration : 0,
           request.publication && request.publication->Current()
               ? request.publication->Current()->view.handle.imageGeneration : 0,
           request.targetGeneration.value,
           request.targetIdentity.surface.generation,
           request.targetIdentity.drawable.value,
           static_cast<uint64_t>(reinterpret_cast<uintptr_t>(acquired.acquireSemaphore)),
           static_cast<uint64_t>(reinterpret_cast<uintptr_t>(acquired.acquireFence))});
    }
    return receipt;
  };
  if (!request.publication)
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::STALE_SOURCE),
                  VulkanSdrPresentationBlocker::PUBLICATION_POINTER_MISSING);
  if (!request.publication->Current())
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::STALE_SOURCE),
                  VulkanSdrPresentationBlocker::NO_PUBLICATION);
  auto validationBlocker = VulkanSdrPresentationBlocker::NONE;
  if (!ValidateRequest(request, validationBlocker))
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::STALE_PRESENTATION_TARGET),
                  validationBlocker);
  if (m_executor && m_executor->IsPending())
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_PENDING),
                  VulkanSdrPresentationBlocker::EXECUTOR_PENDING);

  const auto& output = *request.publication->Current();
  m_lastReceipt = {};
  m_lastReceipt.publicationGeneration = output.outputTransformGeneration;
  m_lastReceipt.targetGeneration = request.targetGeneration;
  m_lastReceipt.swapchainGeneration = m_target->Swapchain()->Generation();
  if (!m_executor)
  {
    m_executor = std::make_unique<VulkanWaylandPresentationExecutor>(
        *request.publication, *m_target->Swapchain(), *m_target->Lifecycle(), *m_commandPool,
        *m_completion, *m_queueAuthority, m_presentQueue, m_identity, m_api);
    m_executor->SetCommandOrigin(m_commandOrigin);
    m_executor->SetDiagnosticOpportunityIdentity(request.diagnosticOpportunityIdentity);
    m_executor->SetPresentationFeedbackIdentity(request.presentationFeedbackId);
  }
  else if (!m_executor->IsWaitingForPresentRelease())
  {
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_PENDING),
                  VulkanSdrPresentationBlocker::EXECUTOR_NOT_WAITING_FOR_RELEASE);
  }
  m_linearDescriptionAttempt.reset();
  if (request.linearDescription)
  {
    const auto description = request.linearDescription->GetSnapshot();
    m_linearDescriptionAttempt = LinearDescriptionAttempt{
        request.linearDescription, description.identity, description.preparedResourceGeneration,
        request.targetGeneration.value, request.publication, request.targetIdentity, request.realization,
        m_target->Swapchain()->Format(), output.view.handle, output.outputTransformGeneration,
        output.realizationGeneration, output.workTicket};
  }
  m_executor->SetDiagnosticOpportunityIdentity(request.diagnosticOpportunityIdentity);
  m_executor->SetPresentationFeedbackIdentity(request.presentationFeedbackId);
  m_executor->SetNativeFeedbackOwner(request.feedbackOwner);
  m_executor->SetVideoPresentationAuthority(request.videoPermitOutput,
                                           request.videoPermitCallbacks);
  executeCalled = true;
  std::function<bool(const VulkanWaylandPresentOperationIdentity&)> linearIssue;
  if (m_linearDescriptionAttempt)
  {
    linearIssue = [this, &request](const VulkanWaylandPresentOperationIdentity& operation)
    {
      return LinearDescriptionCurrent() && request.beforeNativePresent(operation);
    };
  }
  const auto& issue = m_linearDescriptionAttempt ? linearIssue : request.beforeNativePresent;
  const auto status = m_executor->Execute(request.semaphoreIndex, 0, issue,
                                          &nativePresentOperation);
  m_lastReceipt.executorStatus = status;
  m_lastReceipt.executorInvalidInput = m_executor->InvalidInputReason();
  m_lastReceipt.executorStatusValid = true;
  m_lastReceipt.acquiredImage = m_executor->AcquiredImage();
  m_lastReceipt.commandBuffer = m_executor->Recording().commandBuffer;
  if (const auto* record = m_target->Lifecycle()->Record(m_lastReceipt.acquiredImage.index))
    m_lastReceipt.renderFinishedSemaphore = record->renderFinishedSemaphore;
  m_lastReceipt.nativeSubmitAttempted = m_commandPool->LastSubmitAttempted();
  m_lastReceipt.nativeSubmitResult = m_commandPool->LastSubmitResult();
  switch (status)
  {
    case VulkanWaylandPresentationStatus::SUCCESS:
      m_lastReceipt.result = VulkanSdrWaylandPresentationResult::PRESENTED;
      m_lastReceipt.imageIndex = m_executor->AcquiredImage().index;
      m_lastReceipt.imageGeneration = m_executor->AcquiredImage().imageGeneration;
      m_lastReceipt.applicationCompletion = m_executor->CompletionToken();
      return finish(m_lastReceipt, VulkanSdrPresentationBlocker::NONE);
    case VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE),
                    VulkanSdrPresentationBlocker::ACQUIRE_NOT_READY);
    case VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE),
                    VulkanSdrPresentationBlocker::ACQUIRE_TIMEOUT);
    case VulkanWaylandPresentationStatus::ACQUIRE_PENDING:
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE),
                    VulkanSdrPresentationBlocker::ACQUIRE_PENDING);
    case VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING:
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE),
                    VulkanSdrPresentationBlocker::ACQUIRE_CANCEL_PENDING);
    case VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED:
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE),
                    VulkanSdrPresentationBlocker::ACQUIRE_CANCEL_BLOCKED);
    case VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::STALE_SOURCE),
                    VulkanSdrPresentationBlocker::STALE_REQUEST);
    case VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING:
      // Retain the executor and exact acquired image until its present fence is observed.
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE),
                    VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_PENDING);
    case VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_READY:
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE),
                    VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_READY);
    case VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_UNSUPPORTED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED),
                    VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_UNSUPPORTED);
    case VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_FAILED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED),
                    VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_FAILED);
    case VulkanWaylandPresentationStatus::ACQUIRE_SUBOPTIMAL:
      m_lastReceipt.result = VulkanSdrWaylandPresentationResult::SUBOPTIMAL;
      m_lastReceipt.imageIndex = m_executor->AcquiredImage().index;
      m_lastReceipt.imageGeneration = m_executor->AcquiredImage().imageGeneration;
      m_lastReceipt.applicationCompletion = m_executor->CompletionToken();
      return finish(m_lastReceipt, VulkanSdrPresentationBlocker::NONE);
    case VulkanWaylandPresentationStatus::PENDING:
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_PENDING),
                    VulkanSdrPresentationBlocker::COMPLETION_PENDING);
    case VulkanWaylandPresentationStatus::COMPLETE:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PRESENTED),
                    VulkanSdrPresentationBlocker::NONE);
    case VulkanWaylandPresentationStatus::INVALID_INPUT:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::INVALID_REQUEST),
                    VulkanSdrPresentationBlocker::INVALID_INPUT);
    case VulkanWaylandPresentationStatus::AUTHORIZATION_REJECTED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::INVALID_REQUEST),
                    VulkanSdrPresentationBlocker::ACQUIRE_AUTHORIZATION_REJECTED);
    case VulkanWaylandPresentationStatus::ACQUIRE_OUT_OF_DATE:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::OUT_OF_DATE),
                    VulkanSdrPresentationBlocker::ACQUIRE_OUT_OF_DATE);
    case VulkanWaylandPresentationStatus::ACQUIRE_SURFACE_LOST:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::SURFACE_LOST),
                    VulkanSdrPresentationBlocker::ACQUIRE_SURFACE_LOST);
    case VulkanWaylandPresentationStatus::ACQUIRE_DEVICE_LOST:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::DEVICE_LOST),
                    VulkanSdrPresentationBlocker::ACQUIRE_DEVICE_LOST);
    case VulkanWaylandPresentationStatus::ACQUIRE_FAILED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE),
                    VulkanSdrPresentationBlocker::ACQUIRE_FAILED);
    case VulkanWaylandPresentationStatus::COMMAND_BEGIN_FAILED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::SUBMISSION_FAILED),
                    VulkanSdrPresentationBlocker::COMMAND_BEGIN_FAILED);
    case VulkanWaylandPresentationStatus::COMMAND_END_FAILED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::SUBMISSION_FAILED),
                    VulkanSdrPresentationBlocker::COMMAND_END_FAILED);
    case VulkanWaylandPresentationStatus::SUBMIT_FAILED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::SUBMISSION_FAILED),
                    VulkanSdrPresentationBlocker::SUBMIT_FAILED);
    case VulkanWaylandPresentationStatus::PRESENT_FAILED:
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PRESENT_FAILED),
                    VulkanSdrPresentationBlocker::PRESENT_FAILED);
    case VulkanWaylandPresentationStatus::CONTAINED:
    case VulkanWaylandPresentationStatus::COMPLETION_FAILED:
      m_executor.reset();
      m_linearDescriptionAttempt.reset();
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED),
                    VulkanSdrPresentationBlocker::COMPLETION_FAILED);
  }
  m_executor.reset();
  m_linearDescriptionAttempt.reset();
  return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::INVALID_REQUEST),
                VulkanSdrPresentationBlocker::OTHER_RETURN);
}

VulkanSdrWaylandPresentationReceipt VulkanSdrWaylandPresentationCoordinator::PresentDirect(
    const VulkanSdrWaylandPresentationRequest& request,
    const VulkanWaylandAcquiredImage& acquired,
    const VulkanGpuCompletionDependency& writerCompletion,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    uint64_t outputTransformGeneration) noexcept
{
  using Result = VulkanSdrWaylandPresentationResult;
  using Blocker = VulkanSdrPresentationBlocker;
  using Status = VulkanWaylandPresentationStatus;
  const auto reject = [&](Result result, Blocker blocker) {
    VulkanSdrWaylandPresentationReceipt receipt;
    receipt.result = result;
    receipt.diagnosticBlocker = blocker;
    receipt.diagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
    return receipt;
  };
  // The conventional and direct routes must never own concurrent executors.
  if (m_executor)
    return reject(Result::COMPLETION_PENDING, Blocker::EXECUTOR_PENDING);
  if (request.publication || !ticket.IsValid() || !outputTransformGeneration ||
      !writerCompletion.IsValid() || !acquired.IsValid() || !acquired.acquireSerial ||
      !request.targetIdentity.IsValid() || !request.targetGeneration.IsValid() ||
      !request.geometry.IsValid() || !request.linearDescription || !request.beforeNativePresent)
    return reject(Result::INVALID_REQUEST, Blocker::REQUEST_INVALID);
  if (!m_target || !m_target->IsReady() || !m_commandPool || !m_completion || !m_queueAuthority)
    return reject(Result::STALE_PRESENTATION_TARGET, Blocker::TARGET_NOT_READY);
  const auto& native = m_target->Identity();
  auto& swapchain = *m_target->Swapchain();
  if (native.executionContext != m_identity || request.executionContext != m_identity ||
      request.realization.executionContext != m_identity ||
      writerCompletion.Token().executionContext != m_identity ||
      ticket.executionContextGeneration != m_identity.contextGeneration ||
      ticket.presentationTargetIdentity != request.targetIdentity ||
      ticket.presentationTargetGeneration != request.targetGeneration.value ||
      native.presentationGeneration != request.targetGeneration.value ||
      native.surface != request.surfaceIdentity || native.surface != request.targetIdentity.surface ||
      native.drawable != request.drawableGeneration || native.drawable != request.targetIdentity.drawable ||
      native.swapchainGeneration != request.realizationGeneration ||
      native.swapchainGeneration != acquired.swapchainGeneration ||
      native.swapchainGeneration != swapchain.Generation() || request.geometry != m_target->Geometry() ||
      request.geometry.drawableExtent.Width() != static_cast<int>(swapchain.Extent().width) ||
      request.geometry.drawableExtent.Height() != static_cast<int>(swapchain.Extent().height))
    return reject(Result::STALE_PRESENTATION_TARGET, Blocker::TARGET_OR_RUNTIME_MISMATCH);
  const auto description = request.linearDescription->GetSnapshot();
  const auto descriptionCurrent = [&]() {
    const auto live = request.linearDescription->GetSnapshot();
    return live.identity == description.identity &&
           live.preparedResourceGeneration == description.preparedResourceGeneration &&
           MatchesVulkanLinearSdrPresentationDescription(
               request.realization, swapchain.Format(), swapchain.Format(),
               request.realization.sdrReferenceWhiteNits, request.targetIdentity, ticket, live);
  };
  if (!descriptionCurrent())
    return reject(Result::STALE_PRESENTATION_TARGET, Blocker::SDR_COMPATIBILITY_MISMATCH);

  m_lastDiagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
  m_lastReceipt = {};
  m_lastReceipt.targetGeneration = request.targetGeneration;
  m_lastReceipt.swapchainGeneration = acquired.swapchainGeneration;
  m_lastReceipt.diagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
  m_linearDescriptionAttempt.reset();
  m_executor = std::make_unique<VulkanWaylandPresentationExecutor>(
      swapchain, *m_target->Lifecycle(), *m_commandPool, *m_completion, *m_queueAuthority,
      m_presentQueue, m_identity);
  m_executor->SetCommandOrigin(m_commandOrigin);
  m_executor->SetDiagnosticOpportunityIdentity(request.diagnosticOpportunityIdentity);
  m_executor->SetPresentationFeedbackIdentity(request.presentationFeedbackId);
  m_executor->SetNativeFeedbackOwner(request.feedbackOwner);
  m_executor->SetVideoPresentationAuthority(request.videoPermitOutput, request.videoPermitCallbacks);
  // ExecuteDirect does not defer native issue across calls. Keep the live attachment
  // callback call-scoped, exactly as for the conventional route.
  const auto issue = [&](const VulkanWaylandPresentOperationIdentity& operation) {
    return descriptionCurrent() && request.beforeNativePresent(operation);
  };
  const auto status = m_executor->ExecuteDirect(acquired, writerCompletion, ticket,
      outputTransformGeneration, issue, &m_lastReceipt.nativePresentOperation);
  m_lastReceipt.executorStatus = status;
  m_lastReceipt.executorInvalidInput = m_executor->InvalidInputReason();
  m_lastReceipt.executorStatusValid = true;
  m_lastReceipt.acquiredImage = m_executor->AcquiredImage();
  m_lastReceipt.commandBuffer = m_executor->Recording().commandBuffer;
  m_lastReceipt.applicationCompletion = m_executor->CompletionToken();
  if (m_lastReceipt.acquiredImage.IsValid())
  {
    m_lastReceipt.imageIndex = m_lastReceipt.acquiredImage.index;
    m_lastReceipt.imageGeneration = m_lastReceipt.acquiredImage.imageGeneration;
    if (const auto* record = m_target->Lifecycle()->Record(m_lastReceipt.imageIndex))
    {
      m_lastReceipt.renderFinishedSemaphore = record->renderFinishedSemaphore;
      m_lastReceipt.nativeSubmitAttempted = record->directHandoffAttempted;
      if (record->directHandoffAttempted)
        m_lastReceipt.nativeSubmitResult = m_commandPool->LastSubmitResult();
    }
  }
  if (status == Status::SUCCESS || status == Status::ACQUIRE_SUBOPTIMAL)
  {
    m_lastReceipt.result = status == Status::SUCCESS ? Result::PRESENTED : Result::SUBOPTIMAL;
    return MakeReceipt(m_lastReceipt.result);
  }
  // A contained executor is still the reconciliation owner; never discard it on
  // a reported present failure. An unsubmitted claim stays with the WSI owner.
  if (!m_executor->IsPending())
    m_executor.reset();
  m_lastReceipt.result = status == Status::INVALID_INPUT ? Result::INVALID_REQUEST :
      status == Status::PRESENT_FAILED ? Result::PRESENT_FAILED : Result::SUBMISSION_FAILED;
  m_lastReceipt.diagnosticBlocker = status == Status::INVALID_INPUT ? Blocker::INVALID_INPUT :
      status == Status::PRESENT_FAILED ? Blocker::PRESENT_FAILED : Blocker::SUBMIT_FAILED;
  return MakeReceipt(m_lastReceipt.result);
}

VulkanSdrWaylandPresentationReceipt VulkanSdrWaylandPresentationCoordinator::PresentNativeGui(
    const VulkanSdrWaylandPresentationRequest& request,
    const VulkanWaylandAcquiredImage& acquired,
    VulkanGuiTargetPool& guiPool, VulkanGuiCompletedTargetLease& lease,
    const VulkanGuiCurrentContentIdentity& content,
    const VulkanFusedOutputPipelineResult& pipeline,
    std::unique_ptr<VulkanCompositionDescriptorSet>& descriptor,
    VulkanFusedOutputRecordRequest draw) noexcept
{
  using Result = VulkanSdrWaylandPresentationResult;
  using Blocker = VulkanSdrPresentationBlocker;
  using Status = VulkanWaylandPresentationStatus;
  const auto reject = [&](Result result, Blocker blocker) {
    VulkanSdrWaylandPresentationReceipt receipt;
    receipt.result = result;
    receipt.diagnosticBlocker = blocker;
    receipt.diagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
    return receipt;
  };
  if (m_executor)
    return reject(Result::COMPLETION_PENDING, Blocker::EXECUTOR_PENDING);
  if (request.publication || request.videoPermitOutput || !request.targetIdentity.IsValid() ||
      !request.targetGeneration.IsValid() || !request.geometry.IsValid() ||
      !request.beforeNativePresent || !request.linearDescription || !acquired.IsValid() ||
      !acquired.acquireSerial || !descriptor || !content.IsValid() || !lease.IsValid())
    return reject(Result::INVALID_REQUEST, Blocker::REQUEST_INVALID);
  if (!m_target || !m_target->IsReady() || !m_commandPool || !m_completion || !m_queueAuthority)
    return reject(Result::STALE_PRESENTATION_TARGET, Blocker::TARGET_NOT_READY);
  const auto& native = m_target->Identity();
  auto& swapchain = *m_target->Swapchain();
  if (native.executionContext != m_identity || request.executionContext != m_identity ||
      request.realization.executionContext != m_identity ||
      native.presentationGeneration != request.targetGeneration.value ||
      native.surface != request.surfaceIdentity || native.surface != request.targetIdentity.surface ||
      native.drawable != request.drawableGeneration || native.drawable != request.targetIdentity.drawable ||
      native.swapchainGeneration != request.realizationGeneration ||
      native.swapchainGeneration != acquired.swapchainGeneration ||
      native.swapchainGeneration != swapchain.Generation() || request.geometry != m_target->Geometry() ||
      request.geometry.drawableExtent.Width() != static_cast<int>(swapchain.Extent().width) ||
      request.geometry.drawableExtent.Height() != static_cast<int>(swapchain.Extent().height))
    return reject(Result::STALE_PRESENTATION_TARGET, Blocker::TARGET_OR_RUNTIME_MISMATCH);
  const auto description = request.linearDescription->GetSnapshot();
  const auto descriptionCurrent = [&]() {
    const auto live = request.linearDescription->GetSnapshot();
    return live.identity == description.identity &&
           live.preparedResourceGeneration == description.preparedResourceGeneration &&
           MatchesVulkanLinearSdrPresentationDescription(
               request.realization, swapchain.Format(), swapchain.Format(),
               draw.transform.sdrReferenceWhiteNits, request.targetIdentity, std::nullopt, live);
  };
  if (!descriptionCurrent())
    return reject(Result::STALE_PRESENTATION_TARGET, Blocker::SDR_COMPATIBILITY_MISMATCH);
  m_lastDiagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
  m_lastReceipt = {};
  m_lastReceipt.targetGeneration = request.targetGeneration;
  m_lastReceipt.swapchainGeneration = acquired.swapchainGeneration;
  m_lastReceipt.diagnosticOpportunityIdentity = request.diagnosticOpportunityIdentity;
  m_linearDescriptionAttempt.reset();
  m_executor = std::make_unique<VulkanWaylandPresentationExecutor>(
      swapchain, *m_target->Lifecycle(), *m_commandPool, *m_completion, *m_queueAuthority,
      m_presentQueue, m_identity);
  m_executor->SetCommandOrigin(m_commandOrigin);
  m_executor->SetDiagnosticOpportunityIdentity(request.diagnosticOpportunityIdentity);
  m_executor->SetPresentationFeedbackIdentity(request.presentationFeedbackId);
  m_executor->SetNativeFeedbackOwner(request.feedbackOwner);
  const auto issue = [&](const VulkanWaylandPresentOperationIdentity& operation) {
    return descriptionCurrent() && request.beforeNativePresent(operation);
  };
  // Keep the local transform intact for the call-scoped description check.
  const auto status = m_executor->ExecuteNativeGui(acquired, guiPool, lease, content,
      pipeline, descriptor, draw, issue, &m_lastReceipt.nativePresentOperation);
  m_lastReceipt.executorStatus = status;
  m_lastReceipt.executorInvalidInput = m_executor->InvalidInputReason();
  m_lastReceipt.executorStatusValid = true;
  m_lastReceipt.acquiredImage = m_executor->AcquiredImage();
  m_lastReceipt.commandBuffer = m_executor->Recording().commandBuffer;
  m_lastReceipt.applicationCompletion = m_executor->CompletionToken();
  if (m_lastReceipt.acquiredImage.IsValid())
  {
    m_lastReceipt.imageIndex = m_lastReceipt.acquiredImage.index;
    m_lastReceipt.imageGeneration = m_lastReceipt.acquiredImage.imageGeneration;
    m_lastReceipt.renderFinishedSemaphore = swapchain.RenderFinishedSemaphore(acquired.index);
    m_lastReceipt.nativeSubmitAttempted = m_lastReceipt.applicationCompletion.IsValid() ||
                                         status == Status::SUBMIT_FAILED;
    if (m_lastReceipt.nativeSubmitAttempted)
      m_lastReceipt.nativeSubmitResult = m_commandPool->LastSubmitResult();
  }
  if (status == Status::SUCCESS || status == Status::ACQUIRE_SUBOPTIMAL)
    return MakeReceipt(status == Status::SUCCESS ? Result::PRESENTED : Result::SUBOPTIMAL);
  if (!m_executor->IsPending())
    m_executor.reset();
  m_lastReceipt.result = status == Status::INVALID_INPUT ? Result::INVALID_REQUEST :
      status == Status::PRESENT_FAILED ? Result::PRESENT_FAILED : Result::SUBMISSION_FAILED;
  m_lastReceipt.diagnosticBlocker = status == Status::INVALID_INPUT ? Blocker::INVALID_INPUT :
      status == Status::PRESENT_FAILED ? Blocker::PRESENT_FAILED : Blocker::SUBMIT_FAILED;
  return MakeReceipt(m_lastReceipt.result);
}

VulkanSdrWaylandPresentationReceipt
VulkanSdrWaylandPresentationCoordinator::Reconcile(
    uint64_t diagnosticOpportunityIdentity,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent) noexcept
{
  std::optional<VulkanWaylandPresentOperation> nativePresentOperation;
  m_lastDiagnosticOpportunityIdentity = diagnosticOpportunityIdentity;
  if (m_executor)
    m_executor->SetDiagnosticOpportunityIdentity(diagnosticOpportunityIdentity);
  const bool pendingBefore = m_executor != nullptr;
  const auto stateBefore = m_executor ? m_executor->Status()
                                      : VulkanWaylandPresentationStatus::COMPLETE;
  const bool releaseBefore = m_executor && m_executor->IsWaitingForPresentRelease();
  const auto finish = [this, pendingBefore, stateBefore, releaseBefore, &nativePresentOperation](
                          VulkanSdrWaylandPresentationReceipt receipt,
                          VulkanWaylandPresentationStatus executorResult) noexcept {
    receipt.diagnosticOpportunityIdentity = m_lastDiagnosticOpportunityIdentity;
    receipt.nativePresentOperation = nativePresentOperation;
    const auto acquired = m_executor ? m_executor->AcquiredImage() : receipt.acquiredImage;
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(receipt.result), 302,
          {m_lastDiagnosticOpportunityIdentity,
           static_cast<uint64_t>(executorResult), static_cast<uint64_t>(stateBefore),
           m_executor ? static_cast<uint64_t>(m_executor->Status())
                      : static_cast<uint64_t>(VulkanWaylandPresentationStatus::COMPLETE),
           pendingBefore, m_executor != nullptr, releaseBefore,
           m_executor && m_executor->IsWaitingForPresentRelease(), acquired.index,
           acquired.imageGeneration,
           m_executor ? m_executor->CompletionToken().timelineValue : 0,
           KODI::UTILS::CurrentFlightApplicationIteration()});
    VulkanSdrPresentationBlocker edgeBlocker = VulkanSdrPresentationBlocker::OTHER_RETURN;
    if (executorResult == VulkanWaylandPresentationStatus::PENDING ||
        executorResult == VulkanWaylandPresentationStatus::COMPLETE)
      edgeBlocker = executorResult == VulkanWaylandPresentationStatus::PENDING
                        ? VulkanSdrPresentationBlocker::COMPLETION_PENDING
                        : VulkanSdrPresentationBlocker::NONE;
    else if (executorResult == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
      edgeBlocker = VulkanSdrPresentationBlocker::ACQUIRE_PENDING;
    else if (executorResult == VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY ||
             executorResult == VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT)
      edgeBlocker = executorResult == VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT
                        ? VulkanSdrPresentationBlocker::ACQUIRE_TIMEOUT
                        : VulkanSdrPresentationBlocker::ACQUIRE_NOT_READY;
    else if (executorResult == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING)
      edgeBlocker = VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_PENDING;
    else if (executorResult == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_READY)
      edgeBlocker = VulkanSdrPresentationBlocker::ACQUIRE_RELEASE_READY;
    const uint64_t dependencyToken = m_executor
                                        ? m_executor->CompletionToken().timelineValue
                                        : receipt.applicationCompletion.timelineValue;
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          static_cast<uint16_t>(executorResult), 342,
          {m_lastDiagnosticOpportunityIdentity, 2,
           static_cast<uint64_t>(executorResult), UINT64_MAX,
           static_cast<uint64_t>(executorResult), static_cast<uint64_t>(stateBefore),
           m_executor ? static_cast<uint64_t>(m_executor->Status())
                      : static_cast<uint64_t>(VulkanWaylandPresentationStatus::COMPLETE),
           pendingBefore, m_executor != nullptr, dependencyToken, SdrNextEdge(edgeBlocker),
           static_cast<uint64_t>(SdrNextEdgeAsync(edgeBlocker))});
    return receipt;
  };
  if (!m_executor)
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PRESENTED),
                  VulkanWaylandPresentationStatus::COMPLETE);
  std::function<bool(const VulkanWaylandPresentOperationIdentity&)> linearIssue;
  if (m_linearDescriptionAttempt && beforeNativePresent)
  {
    linearIssue = [this, &beforeNativePresent](const VulkanWaylandPresentOperationIdentity& operation)
    {
      return LinearDescriptionCurrent() && beforeNativePresent(operation);
    };
  }
  const auto& issue = m_linearDescriptionAttempt ? linearIssue : beforeNativePresent;
  if (m_executor->IsWaitingForPresentRelease())
  {
    const auto status = m_executor->Reconcile(issue, &nativePresentOperation);
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY ||
        status == VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT)
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE), status);
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING)
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE), status);
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_READY)
      return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE), status);
    m_executor.reset();
    m_linearDescriptionAttempt.reset();
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED), status);
  }
  const auto status = m_executor->Reconcile(issue, &nativePresentOperation);
  if (status == VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY ||
      status == VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT ||
      status == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PENDING_NO_IMAGE), status);
  if (status == VulkanWaylandPresentationStatus::PENDING)
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_PENDING), status);
  if (status == VulkanWaylandPresentationStatus::CONTAINED)
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED), status);
  if (status == VulkanWaylandPresentationStatus::COMPLETE)
  {
    m_executor.reset();
    m_linearDescriptionAttempt.reset();
    return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::PRESENTED), status);
  }
  m_executor.reset();
  m_linearDescriptionAttempt.reset();
  return finish(MakeReceipt(VulkanSdrWaylandPresentationResult::COMPLETION_FAILED), status);
}
} // namespace KODI::RENDERING::VULKAN
