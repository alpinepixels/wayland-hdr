#include "VulkanRuntimePqPresentationGraph.h"

#include "VulkanFusedOutputPrimitive.h"
#include "VulkanRuntimeFrameCoordinator.h"

#include "utils/FlightRecorder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"
#include "windowing/wayland/ImageDescriptionPreparation.h"

#include <atomic>

namespace KODI::RENDERING::VULKAN
{
VulkanRuntimePqPresentationGraph::VulkanRuntimePqPresentationGraph(
    VulkanRuntimeFoundation& foundation,
    VulkanRuntimeWaylandTarget& wayland,
    VulkanRuntimePqOutputGraph& output,
    VulkanWaylandPresentationNativeApi api,
    GraphicsExecutionContextIdentity identity) noexcept
  : m_foundation(&foundation),
    m_wayland(&wayland),
    m_output(&output),
    m_api(api),
    m_identity(identity)
{
}

std::pair<VulkanRuntimePqPresentationGraphStatus,
          std::unique_ptr<VulkanRuntimePqPresentationGraph>>
VulkanRuntimePqPresentationGraph::Create(const VulkanRuntimePqPresentationGraphInput& input)
{
  using Invalid = KODI::UTILS::FlightPqPresentInvalidReason;
  Invalid invalid = Invalid::NONE;
  const auto recordInvalid = [&input](Invalid reason, uint64_t facts1 = 0,
                                      uint64_t facts2 = 0) noexcept
  {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
        static_cast<uint16_t>(reason), 253,
        {0, 0, input.foundation.HasDevice(), input.wayland.IsCoreReady(),
         facts1, facts2, 0, 0, 0, 0, 0, 0});
  };
  if (!input.foundation.HasDevice())
    invalid = Invalid::FOUNDATION_MISSING;
  else if (!input.wayland.IsCoreReady())
    invalid = Invalid::WAYLAND_MISSING;
  else if (input.foundation.Device().PresentFamily() == UINT32_MAX)
    invalid = Invalid::PRESENT_QUEUE_FAMILY_INVALID;
  else if (!input.foundation.Device().QueueAuthority().Contains(
               {input.foundation.Device().PresentFamily(), 0}))
    invalid = Invalid::PRESENT_QUEUE_NOT_AUTHORIZED;
  if (invalid != Invalid::NONE)
  {
    recordInvalid(invalid,
                  input.foundation.HasDevice()
                      ? input.foundation.Device().PresentFamily() : UINT32_MAX,
                  input.foundation.HasDevice()
                      ? input.foundation.Device().QueueAuthority().Contains(
                            {input.foundation.Device().PresentFamily(), 0}) : 0);
    return {VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT, nullptr};
  }

  const auto identity = input.foundation.Device().ExecutionContext();
  const auto& realization = input.wayland.Realization();
  const auto& representation = input.wayland.PreparedPqPresentationRepresentation();
  const bool outputContextMatches = input.output.ExecutionContext() == identity;
  const bool realizationContextMatches = realization.executionContext == identity;
  const bool candidateValid = input.output.CandidateIdentity().IsValid();
  const bool runtimeGenerationValid = input.output.RuntimeGeneration() != 0;
  // Packed ST 2084 and native linear FP16 are the two physical storages of the logical PQ
  // output; output target, realization and representation must agree on exactly one of them.
  const auto hdrPixelTransfer = realization.hdrPixelTransfer;
  const VkFormat expectedFormat = VulkanHdrOutputFormat(hdrPixelTransfer);
  const bool outputFormatValid = input.output.Format() == expectedFormat;
  const bool realizationFormatValid = realization.format == expectedFormat;
  const bool surfaceEncodingValid = realization.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ;
  const bool transferValid = realization.transfer == KODI::VIDEO::OutputColorTransfer::PQ;
  const bool primariesValid = realization.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020;
  const bool depthValid = realization.channelDepth == VulkanHdrOutputChannelDepth(hdrPixelTransfer);
  const bool representationPresent = representation.has_value();
  const bool representationValid = representationPresent && representation->IsValid();
  const bool representationFormatValid = representationValid &&
      representation->format == expectedFormat;
  const bool representationExtentValid = representationValid &&
      representation->extent.width == input.output.Extent().width &&
      representation->extent.height == input.output.Extent().height;
  const bool representationSignalValid = representationValid &&
      representation->signal.signal == (hdrPixelTransfer == VulkanHdrPixelTransfer::LINEAR
                                            ? VulkanWaylandPresentationSignal::HDR_LINEAR
                                            : VulkanWaylandPresentationSignal::PQ);
  invalid = !outputContextMatches || !realizationContextMatches
                ? Invalid::EXECUTION_CONTEXT_MISMATCH
            : !candidateValid ? Invalid::CANDIDATE_IDENTITY_INVALID
            : !runtimeGenerationValid ? Invalid::RUNTIME_GENERATION_INVALID
            : !outputFormatValid ? Invalid::OUTPUT_FORMAT_MISMATCH
            : !realizationFormatValid ? Invalid::REALIZATION_FORMAT_MISMATCH
            : !surfaceEncodingValid ? Invalid::SURFACE_ENCODING_MISMATCH
            : !transferValid ? Invalid::TRANSFER_MISMATCH
            : !primariesValid ? Invalid::PRIMARIES_MISMATCH
            : !depthValid ? Invalid::CHANNEL_DEPTH_MISMATCH
            : !representationPresent ? Invalid::REPRESENTATION_ABSENT
            : !representationValid ? Invalid::REPRESENTATION_INVALID
            : !representationFormatValid ? Invalid::REPRESENTATION_FORMAT_MISMATCH
            : !representationExtentValid ? Invalid::REPRESENTATION_EXTENT_MISMATCH
            : !representationSignalValid ? Invalid::REPRESENTATION_SIGNAL_MISMATCH
                                         : Invalid::NONE;
  if (invalid != Invalid::NONE)
  {
    const uint64_t mask = static_cast<uint64_t>(outputContextMatches) |
        (static_cast<uint64_t>(realizationContextMatches) << 1U) |
        (static_cast<uint64_t>(candidateValid) << 2U) |
        (static_cast<uint64_t>(runtimeGenerationValid) << 3U) |
        (static_cast<uint64_t>(outputFormatValid) << 4U) |
        (static_cast<uint64_t>(realizationFormatValid) << 5U) |
        (static_cast<uint64_t>(surfaceEncodingValid) << 6U) |
        (static_cast<uint64_t>(transferValid) << 7U) |
        (static_cast<uint64_t>(primariesValid) << 8U) |
        (static_cast<uint64_t>(depthValid) << 9U) |
        (static_cast<uint64_t>(representationPresent) << 10U) |
        (static_cast<uint64_t>(representationValid) << 11U) |
        (static_cast<uint64_t>(representationFormatValid) << 12U) |
        (static_cast<uint64_t>(representationExtentValid) << 13U) |
        (static_cast<uint64_t>(representationSignalValid) << 14U);
    recordInvalid(invalid,
                  mask,
                  input.output.RuntimeGeneration());
    return {VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT, nullptr};
  }

  return {VulkanRuntimePqPresentationGraphStatus::SUCCESS,
          std::unique_ptr<VulkanRuntimePqPresentationGraph>(
              new VulkanRuntimePqPresentationGraph(input.foundation, input.wayland,
                                                   input.output, input.presentationApi, identity))};
}

bool VulkanRuntimePqPresentationGraph::CanPresent(bool acceptedVideoAcquire) const noexcept
{
  // Preserve the production short-circuit order: later accessors are only called after their
  // owning objects and earlier prerequisites have passed. The mask is an observation of these
  // same checks, not a second admission policy.
  uint16_t firstFailedPredicate{};
  uint64_t passed{};
  static std::atomic<uint64_t> nextDiagnosticId{1};
  const uint64_t diagnosticId = KODI::UTILS::FlightRecorderIsEnabled()
                                    ? nextDiagnosticId.fetch_add(1, std::memory_order_relaxed)
                                    : 0;
  const VulkanCompletedPqOutput* output{};
  const auto pass = [this, &passed, diagnosticId, &output](unsigned bit, bool value) noexcept
  {
    if (value)
      passed |= uint64_t{1} << bit;
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
          value ? KODI::UTILS::FlightEvent::STATE : KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(value), 283,
          {diagnosticId,
           m_output && m_output->CandidateIdentity().IsValid()
               ? m_output->CandidateIdentity().value
               : 0,
           m_output ? m_output->RuntimeGeneration() : 0,
           static_cast<uint64_t>(bit + 1), static_cast<uint64_t>(value), 1,
           static_cast<uint64_t>(value), m_identity.contextGeneration,
           output ? output->view.handle.targetGeneration : 0,
           output && output->videoSourceIdentity ? output->videoSourceIdentity->epoch : 0,
           output && output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0,
           output && output->workTicket ? output->workTicket->identity.value : 0});
    return value;
  };
  bool result = pass(0, m_foundation != nullptr);
  if (!result) firstFailedPredicate = 1;
  if (result)
  {
    result = pass(1, m_wayland != nullptr);
    if (!result) firstFailedPredicate = 2;
  }
  if (result)
  {
    result = pass(2, m_output != nullptr);
    if (!result) firstFailedPredicate = 3;
  }
  if (result)
  {
    result = pass(3, m_wayland->Target().IsReady());
    if (!result) firstFailedPredicate = 4;
  }
  if (result)
  {
    output = acceptedVideoAcquire ? AcceptedVideoAcquireOutput() : ReadyOutput();
    // The first VIDEO_GUI output has one immutable retention seal. Once ownership moves from
    // that optional into the presentation executor, ReadyOutput() correctly stops exposing it
    // as a fresh output. First-presentation readiness may still validate the same sealed source
    // through RetainedFirstCandidateVideoOutput(); that accessor proves the executor's source
    // and lease still match the seal, and never falls through to a newer publication.
    if (!acceptedVideoAcquire && !output && m_firstCandidateVideoOutputIdentity)
      output = RetainedFirstCandidateVideoOutput();
    result = pass(4, output != nullptr);
    if (!result) firstFailedPredicate = 5;
  }
  const VulkanWaylandSwapchain* swapchain{};
  const VulkanWaylandFrameLifecycle* lifecycle{};
  if (result)
  {
    swapchain = m_wayland->Target().Swapchain();
    result = pass(5, swapchain != nullptr);
    if (!result) firstFailedPredicate = 6;
  }
  if (result)
  {
    lifecycle = m_wayland->Target().Lifecycle();
    result = pass(6, lifecycle != nullptr);
    if (!result) firstFailedPredicate = 7;
  }
  if (result)
  {
    result = pass(7, swapchain->IsValid());
    if (!result) firstFailedPredicate = 8;
  }
  if (result)
  {
    result = pass(8, swapchain->ExecutionContext() == m_identity);
    if (!result) firstFailedPredicate = 9;
  }
  if (result)
  {
    result = pass(9, IsVulkanPqPresentationCompatible(
                         *output, m_wayland->Realization(), *swapchain));
    if (!result) firstFailedPredicate = 10;
  }
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    const auto source = output ? output->videoSourceIdentity : std::nullopt;
    const auto ticket = output ? output->workTicket : std::nullopt;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        result ? KODI::UTILS::FlightEvent::ADMIT : KODI::UTILS::FlightEvent::REJECT,
        firstFailedPredicate, 271,
        {diagnosticId, passed, firstFailedPredicate,
         output ? output->candidate.value : (m_output ? m_output->CandidateIdentity().value : 0),
         output ? output->runtimeGeneration : (m_output ? m_output->RuntimeGeneration() : 0),
         source ? source->epoch : 0, source ? source->sequence : 0,
         source ? source->timelineGeneration : 0,
         ticket ? ticket->identity.value : 0,
         output ? output->view.handle.targetGeneration : 0,
         swapchain ? swapchain->Generation() : 0,
         m_identity.contextGeneration});
  }
  return result;
}

const VulkanCompletedPqOutput* VulkanRuntimePqPresentationGraph::ReadyOutput() const noexcept
{
  if (m_pendingCopy || m_pendingAcquirePermit || m_discardedFirstOutputRetirement || m_directExecutor)
    return nullptr;
  const VulkanCompletedPqOutput* output{};
  int reason{};
  bool available{};
  if (m_firstCandidateVideoOutput)
  {
    output = &*m_firstCandidateVideoOutput;
    available = true;
  }
  else if (m_firstCandidateVideoOutputIdentity)
    reason = 3; // The sealed first output is in/has completed its executor; never select a newer one.
  else if (m_executor)
  {
    if (m_executor->State() != VulkanWaylandPresentationStatus::COMPLETE ||
        m_executor->IsWaitingForPresentRelease())
      reason = m_executor->State() != VulkanWaylandPresentationStatus::COMPLETE ? 1 : 2;
    else
    {
      output = m_executor->CompletedSource();
      available = output != nullptr;
    }
  }
  else if (m_output && m_output->Publication().Current())
  {
    output = &*m_output->Publication().Current();
    available = true;
  }
  else
    reason = 3;

  if (reason == 0 && !available)
    reason = 4;
  if (reason == 0 && !output->IsValid())
    reason = 5;
  if (reason == 0 && (!m_output || output->candidate != m_output->CandidateIdentity()))
    reason = 6;
  if (reason == 0 && (!m_output || output->runtimeGeneration != m_output->RuntimeGeneration()))
    reason = 7;
  if (reason == 0 && output->executionContext != m_identity)
    reason = 8;
  if (reason == 0 && (!m_wayland || !m_wayland->Target().IsReady()))
    reason = 9;
  if (reason == 0)
  {
    const auto* swapchain = m_wayland->Target().Swapchain();
    if (!swapchain)
      reason = 10;
    else if (!IsVulkanPqPresentationCompatible(*output, m_wayland->Realization(), *swapchain))
      reason = 11;
  }

  ReadyOutputDiagnosticState state;
  state.reason = reason;
  state.owner = output ? output->candidate.value : (m_output ? m_output->CandidateIdentity().value : 0);
  state.runtimeGeneration = output ? output->runtimeGeneration : (m_output ? m_output->RuntimeGeneration() : 0);
  if (output && output->videoSourceIdentity)
  {
    state.frameEpoch = output->videoSourceIdentity->epoch;
    state.frameSequence = output->videoSourceIdentity->sequence;
    state.frameTimeline = output->videoSourceIdentity->timelineGeneration;
  }
  state.targetGeneration = output ? output->view.handle.targetGeneration : 0;
  if (state != m_lastReadyOutputDiagnostic)
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT,
        reason == 0 ? KODI::UTILS::FlightEvent::SELECT : KODI::UTILS::FlightEvent::DEFER,
        static_cast<uint16_t>(reason == 0), 207,
        {state.frameEpoch, state.frameSequence, state.frameTimeline,
         output ? output->view.handle.poolGeneration : 0,
         output ? output->view.handle.slot : 0,
         output ? output->view.handle.slotGeneration : 0, state.targetGeneration,
         state.owner, state.runtimeGeneration, m_identity.contextGeneration,
         static_cast<uint64_t>(reason), m_executor ? static_cast<uint64_t>(m_executor->State()) : 0});
    static constexpr const char* reasons[]{"READY", "PRESENTATION_EXECUTOR_INCOMPLETE",
                                            "PRESENT_RELEASE_PENDING", "OUTPUT_NOT_PUBLISHED",
                                            "COMPLETED_SOURCE_ABSENT", "OUTPUT_INVALID",
                                            "CANDIDATE_OWNER_MISMATCH", "RUNTIME_GENERATION_MISMATCH",
                                            "EXECUTION_CONTEXT_MISMATCH", "WAYLAND_TARGET_NOT_READY",
                                            "SWAPCHAIN_ABSENT", "PRESENTATION_CONTRACT_MISMATCH"};
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGDEBUG,
        "PQ_READY_OUTPUT result={} qualification={} candidate={} runtimeGeneration={} "
        "frame={}:{}:{} targetGeneration={} executorState={} releasePending={}",
        available ? "AVAILABLE" : "BLOCKED", reasons[reason], state.owner, state.runtimeGeneration,
        state.frameEpoch, state.frameSequence, state.frameTimeline, state.targetGeneration,
        m_executor ? static_cast<int>(m_executor->State()) : -1,
        m_executor && m_executor->IsWaitingForPresentRelease());
    m_lastReadyOutputDiagnostic = state;
  }
  return available ? output : nullptr;
}

bool VulkanRuntimePqPresentationGraph::RetainFirstCandidateVideoOutput(
    const ::VideoPictureIdentity& source,
    const KODI::VIDEO::VideoPresentationWorkTicket& workTicket) noexcept
{
  if (m_pendingCopy || m_pendingAcquirePermit || m_discardedFirstOutputRetirement ||
      !m_output || m_executor || m_directExecutor ||
      !source.IsPresentationAdmissible() || !workTicket.IsValid() ||
      workTicket.source != source)
    return false;
  if (m_firstCandidateVideoOutput)
  {
    return m_firstCandidateVideoOutput->IsValid() &&
           m_firstCandidateVideoWorkTicket == workTicket &&
           m_firstCandidateVideoOutput->videoSourceIdentity == std::optional{source};
  }
  if (m_firstCandidateVideoOutputIdentity)
    return false;
  const auto& published = m_output->Publication().Current();
  if (!published || !published->IsValid() || !published->videoSourceIdentity ||
      *published->videoSourceIdentity != source || published->workTicket != workTicket ||
      published->candidate != m_output->CandidateIdentity() ||
      published->runtimeGeneration != m_output->RuntimeGeneration() ||
      published->executionContext != m_identity)
    return false;
  const auto exactOutput = published->ExactPresentationOutputIdentity();
  if (!exactOutput)
    return false;
  m_firstCandidateVideoWorkTicket = workTicket;
  m_firstCandidateVideoOutputIdentity = *exactOutput;
  m_firstCandidateVideoOutput = m_output->Publication().Take();
  if (m_firstCandidateVideoOutput)
    return true;
  m_firstCandidateVideoWorkTicket.reset();
  m_firstCandidateVideoOutputIdentity.reset();
  m_firstCandidateVideoRetentionLeaseIdentity.reset();
  return false;
}

bool VulkanRuntimePqPresentationGraph::RetainFirstCandidateVideoOutput(
    const ::VideoPictureIdentity& source,
    const KODI::VIDEO::VideoPresentationWorkTicket& workTicket,
    const KODI::VIDEO::VideoPresentationOutputRetentionLease& retentionLease) noexcept
{
  if (m_pendingCopy || m_pendingAcquirePermit || m_discardedFirstOutputRetirement || !retentionLease.IsValid() ||
      !source.IsPresentationAdmissible() ||
      !workTicket.IsValid() || workTicket.source != source || !m_output || m_executor ||
      m_directExecutor)
    return false;

  if (!m_firstCandidateVideoOutput && !m_firstCandidateVideoOutputIdentity &&
      !RetainFirstCandidateVideoOutput(source, workTicket))
    return false;

  auto* const retained = m_firstCandidateVideoOutput ? &*m_firstCandidateVideoOutput : nullptr;
  if (!retained || !retained->IsValid() || m_firstCandidateVideoWorkTicket != workTicket ||
      retained->videoSourceIdentity != std::optional{source} ||
      retained->candidate != m_output->CandidateIdentity() ||
      retained->runtimeGeneration != m_output->RuntimeGeneration() ||
      retained->executionContext != m_identity)
    return false;

  const auto exactOutput = retained->ExactPresentationOutputIdentity();
  const auto* const leaseOutput = retentionLease.Output();
  const auto* const leaseTicket = retentionLease.WorkTicket();
  if (!exactOutput || !leaseOutput || *leaseOutput != *exactOutput || !leaseTicket ||
      *leaseTicket != workTicket)
    return false;

  if (retained->presentationOutputRetentionLease)
  {
    return *retained->presentationOutputRetentionLease == retentionLease &&
           m_firstCandidateVideoRetentionLeaseIdentity ==
               std::optional{retentionLease.Identity()} && retained->IsValid();
  }

  if (!retained->AttachPresentationRetentionLease(retentionLease))
    return false;
  m_firstCandidateVideoRetentionLeaseIdentity = retentionLease.Identity();
  return true;
}

bool VulkanRuntimePqPresentationGraph::CompleteFirstCandidateVideoOutputPresentation(
    const KODI::VIDEO::VideoPresentationOutputIdentity& output,
    KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity identity) noexcept
{
  if (!output.IsValid() || !identity.IsValid() || !m_firstCandidateVideoOutputIdentity ||
      *m_firstCandidateVideoOutputIdentity != output ||
      !m_firstCandidateVideoRetentionLeaseIdentity ||
      *m_firstCandidateVideoRetentionLeaseIdentity != identity ||
      !m_firstCandidateVideoWorkTicket ||
      output.workTicketIdentity != m_firstCandidateVideoWorkTicket->identity)
    return false;
  m_firstCandidateVideoOutputPromoted = true;
  ClearFirstCandidateVideoOutputSealIfReleased();
  return true;
}

void VulkanRuntimePqPresentationGraph::ClearFirstCandidateVideoOutputSealIfReleased() noexcept
{
  // Keep the immutable identity until both the encoded-output copy and native WSI ownership have
  // terminated. The executor does not release its source target before those obligations finish.
  if (!m_firstCandidateVideoOutputPromoted || m_executor || m_firstCandidateVideoOutput)
    return;
  m_firstCandidateVideoWorkTicket.reset();
  m_firstCandidateVideoOutputIdentity.reset();
  m_firstCandidateVideoRetentionLeaseIdentity.reset();
  m_firstCandidateVideoPresentOperation.reset();
  m_firstCandidateVideoOutputPromoted = false;
  m_firstCandidateVideoCancellationStarted = false;
}

void VulkanRuntimePqPresentationGraph::CaptureFirstCandidatePresentOperation() noexcept
{
  if (!m_executor || !m_firstCandidateVideoOutputIdentity ||
      m_firstCandidateVideoPresentOperation)
    return;
  const auto* const source = m_executor->CompletedSource();
  const auto sourceIdentity = source ? source->ExactPresentationOutputIdentity() : std::nullopt;
  const auto& operation = m_executor->PresentOperation();
  if (sourceIdentity && *sourceIdentity == *m_firstCandidateVideoOutputIdentity && operation &&
      operation->identity.IsValid())
    m_firstCandidateVideoPresentOperation = *operation;
}

bool VulkanRuntimePqPresentationGraph::RetireUnsubmittedFirstCandidateVideoOutput() noexcept
{
  return CanRetireUnsubmittedFirstCandidateVideoOutput() &&
         CancelPendingAcquire() == VulkanRuntimePqPresentationGraphStatus::CANCELLED;
}

bool VulkanRuntimePqPresentationGraph::CanRetireUnsubmittedFirstCandidateVideoOutput() const noexcept
{
  if (m_directExecutor)
    return false;
  if (m_firstCandidateVideoOutput)
  {
    const auto outputIdentity = m_firstCandidateVideoOutput->ExactPresentationOutputIdentity();
    if (!m_firstCandidateVideoOutput->IsValid() || !outputIdentity ||
        !m_firstCandidateVideoOutputIdentity || *outputIdentity != *m_firstCandidateVideoOutputIdentity ||
        !m_firstCandidateVideoWorkTicket ||
        m_firstCandidateVideoOutput->workTicket != m_firstCandidateVideoWorkTicket)
      return false;
    if (m_firstCandidateVideoOutput->presentationOutputRetentionLease)
    {
      if (!m_firstCandidateVideoRetentionLeaseIdentity ||
          !m_firstCandidateVideoOutput->presentationOutputRetentionLease->IsValid() ||
          m_firstCandidateVideoOutput->presentationOutputRetentionLease->Identity() !=
              *m_firstCandidateVideoRetentionLeaseIdentity)
        return false;
    }
    else if (!m_firstCandidateVideoCancellationStarted &&
             (m_firstCandidateVideoRetentionLeaseIdentity || m_executor ||
              m_firstCandidateVideoPresentOperation || m_firstCandidateVideoOutputPromoted))
      return false;
    // An exact preliminary output with no presentation lease, native executor or present
    // operation has never entered native submission. It may start cancellation; a sealed
    // output missing its lease remains invalid unless cancellation already removed it.
  }

  if (!m_executor)
    return !m_firstCandidateVideoOutputIdentity || m_firstCandidateVideoOutput.has_value();

  // The executor may own this exact sealed output while Vulkan image acquisition is waiting.
  // It is cancellable only before any queue submission, and only when its lifecycle proves the
  // sole outstanding WSI ownership is the exact acquired image it can abandon.
  const auto* output = m_executor->CompletedSource();
  const auto outputIdentity = output ? output->ExactPresentationOutputIdentity() : std::nullopt;
  if (!output || !output->IsValid() || !outputIdentity || !m_firstCandidateVideoOutputIdentity ||
      *outputIdentity != *m_firstCandidateVideoOutputIdentity ||
      !m_firstCandidateVideoWorkTicket || output->workTicket != m_firstCandidateVideoWorkTicket ||
      !m_executor->CanCancelBeforeNativeSubmission())
    return false;
  if (output->presentationOutputRetentionLease)
  {
    if (!m_firstCandidateVideoRetentionLeaseIdentity ||
        !output->presentationOutputRetentionLease->IsValid() ||
        output->presentationOutputRetentionLease->Identity() !=
            *m_firstCandidateVideoRetentionLeaseIdentity)
      return false;
  }
  else if (!m_firstCandidateVideoCancellationStarted)
    return false;
  return true;
}

VulkanPqDiscardedPresentationRetirementStatus
VulkanRuntimePqPresentationGraph::ProgressDiscardedFirstCandidateVideoOutputRetirement(
    const KODI::VIDEO::VideoPresentationOutputIdentity& output,
    const KODI::VIDEO::VideoPresentationWorkTicket& workTicket,
    KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity retentionLease) noexcept
{
  using Status = VulkanPqDiscardedPresentationRetirementStatus;
  if (!output.IsValid() || !workTicket.IsValid() || !retentionLease.IsValid())
    return Status::STALE_IDENTITY;
  if (m_discardedFirstOutputRetirement)
  {
    const auto& receipt = *m_discardedFirstOutputRetirement;
    return receipt.output == output && receipt.workTicket == workTicket &&
                   receipt.retentionLease == retentionLease
               ? Status::TERMINAL
               : Status::STALE_IDENTITY;
  }
  if (!m_firstCandidateVideoOutputIdentity ||
      *m_firstCandidateVideoOutputIdentity != output || !m_firstCandidateVideoWorkTicket ||
      *m_firstCandidateVideoWorkTicket != workTicket ||
      !m_firstCandidateVideoRetentionLeaseIdentity ||
      *m_firstCandidateVideoRetentionLeaseIdentity != retentionLease ||
      m_firstCandidateVideoOutputPromoted || !m_wayland || !m_wayland->Target().IsReady())
    return Status::STALE_IDENTITY;

  // A matching compositor DISCARDED result cannot occur for an output that was never handed to
  // the native presenter. Keep the owner sealed if its exact completed output has not moved into
  // the executor.
  if (m_firstCandidateVideoOutput)
    return Status::UNRESOLVED_NATIVE_ISSUE;

  if (m_executor)
  {
    CaptureFirstCandidatePresentOperation();
    if (m_executor->State() != VulkanWaylandPresentationStatus::PENDING &&
        m_executor->State() != VulkanWaylandPresentationStatus::CONTAINED)
      return Status::UNRESOLVED_NATIVE_ISSUE;
    const auto reconciled = Reconcile();
    CaptureFirstCandidatePresentOperation();
    if (reconciled == VulkanRuntimePqPresentationGraphStatus::PENDING)
      return m_executor && m_executor->State() == VulkanWaylandPresentationStatus::PENDING
                 ? Status::WAITING_FOR_GPU
                 : Status::UNRESOLVED_NATIVE_ISSUE;
    if (reconciled != VulkanRuntimePqPresentationGraphStatus::COMPLETE)
      return Status::UNRESOLVED_NATIVE_ISSUE;
  }

  if (!m_firstCandidateVideoPresentOperation ||
      !m_firstCandidateVideoPresentOperation->identity.IsValid() ||
      m_firstCandidateVideoPresentOperation->enqueue !=
          VulkanWaylandPresentEnqueueDisposition::ENQUEUED ||
      (m_firstCandidateVideoPresentOperation->status != VulkanWaylandPresentStatus::SUCCESS &&
       m_firstCandidateVideoPresentOperation->status != VulkanWaylandPresentStatus::SUBOPTIMAL) ||
      !m_firstCandidateVideoPresentOperation->releaseFenceRequired)
    return Status::UNRESOLVED_NATIVE_ISSUE;

  const auto release = m_wayland->ProgressExactPresentReleaseForSupersession(
      m_firstCandidateVideoPresentOperation->identity);
  if (release == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING)
    return Status::WAITING_FOR_PRESENT_RELEASE;
  if (release == VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED)
    return Status::UNSUPPORTED_RELEASE;
  if (release != VulkanWaylandFrameStatus::SUCCESS)
    return Status::FAILED;

  const auto otherReleases = m_wayland->ProgressPresentedReleasesForQuiesce();
  if (otherReleases == VulkanWaylandFrameStatus::PRESENT_RELEASE_PENDING)
    return Status::WAITING_FOR_PRESENT_RELEASE;
  if (otherReleases == VulkanWaylandFrameStatus::PRESENT_RELEASE_UNSUPPORTED)
    return Status::UNSUPPORTED_RELEASE;
  if (otherReleases != VulkanWaylandFrameStatus::SUCCESS ||
      m_wayland->HasOutstandingPresentationOwnership())
    return Status::FAILED;

  // Preserve the terminal proof before dropping the live seal. Host cancellation can defer
  // after this return. A retry must neither repeat native retirement nor authorize new work.
  // RenderManager still retires the source frame through its ordinary retirement owner.
  m_discardedFirstOutputRetirement = DiscardedFirstOutputRetirementReceipt{
      output, workTicket, retentionLease};
  m_firstCandidateVideoWorkTicket.reset();
  m_firstCandidateVideoOutputIdentity.reset();
  m_firstCandidateVideoRetentionLeaseIdentity.reset();
  m_firstCandidateVideoPresentOperation.reset();
  m_firstCandidateVideoCancellationStarted = false;
  return Status::TERMINAL;
}


const VulkanCompletedPqOutput*
VulkanRuntimePqPresentationGraph::AcceptedVideoAcquireOutput() const noexcept
{
  if (!m_executor || !m_executor->HasNativeFeedbackOwner() ||
      !m_executor->AcquiredImage().IsValid() || !m_executor->Permit() ||
      !m_executor->Permit()->IsValid() ||
      (m_executor->State() != VulkanWaylandPresentationStatus::ACQUIRE_PENDING &&
       m_executor->State() != VulkanWaylandPresentationStatus::COMPLETE))
    return nullptr;
  const auto* output = m_executor->CompletedSource();
  if (!output || !output->IsValid() || !output->videoSourceIdentity || !output->workTicket ||
      *output->workTicket != m_executor->Permit()->workTicket ||
      *output->videoSourceIdentity != m_executor->Permit()->source ||
      !m_output || output->candidate != m_output->CandidateIdentity() ||
      output->runtimeGeneration != m_output->RuntimeGeneration() ||
      output->executionContext != m_identity || !m_wayland || !m_wayland->Target().IsReady())
    return nullptr;
  const auto* swapchain = m_wayland->Target().Swapchain();
  return swapchain && IsVulkanPqPresentationCompatible(*output, m_wayland->Realization(),
                                                       *swapchain)
             ? output
             : nullptr;
}

bool VulkanRuntimePqPresentationGraph::ObserveAcceptedVideoAcquireReady() noexcept
{
  if (!AcceptedVideoAcquireOutput())
    return false;
  auto& target = m_wayland->Target();
  auto* swapchain = target.Swapchain();
  auto* lifecycle = target.Lifecycle();
  return swapchain && lifecycle &&
         lifecycle->ResumeAcquiredImage(*swapchain, m_executor->AcquiredImage()) ==
             VulkanWaylandFrameStatus::SUCCESS;
}

VulkanRuntimePqPresentationGraphStatus
VulkanRuntimePqPresentationGraph::PresentCompletedOutput(uint32_t semaphoreIndex,
                                                          uint64_t timeoutNanoseconds,
                                                          std::optional<KODI::VIDEO::VideoPresentationPermit> permit,
                                                          KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks,
    uint64_t presentationFeedbackId,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner) noexcept
{
  if (nativePresentOperation)
    nativePresentOperation->reset();
  if (m_directExecutor || m_pendingCopy || m_pendingAcquirePermit)
    return VulkanRuntimePqPresentationGraphStatus::PENDING;
  if (m_discardedFirstOutputRetirement)
    return VulkanRuntimePqPresentationGraphStatus::NO_COMPLETED_OUTPUT;
  using Invalid = KODI::UTILS::FlightPqPresentInvalidReason;
  const uint64_t invocation = KODI::UTILS::FlightRecorderIsEnabled()
                                  ? ++m_nextDiagnosticInvocation : 0;
  const auto* currentOutput = m_firstCandidateVideoOutput
                                  ? &*m_firstCandidateVideoOutput
                                  : m_executor
                                        ? m_executor->CompletedSource()
                                        : m_firstCandidateVideoOutputIdentity
                                              ? nullptr
                                              : m_output && m_output->Publication().Current()
                                                    ? &*m_output->Publication().Current()
                                                    : nullptr;
  const auto ticket = currentOutput ? currentOutput->workTicket : std::nullopt;
  const auto source = currentOutput ? currentOutput->videoSourceIdentity : std::nullopt;
  const auto targetGeneration = currentOutput ? currentOutput->view.handle.targetGeneration : 0;
  const auto recordDecision = [this, invocation, &ticket, &source, targetGeneration, &permit](
                                  VulkanRuntimePqPresentationGraphStatus decision,
                                  uint64_t executorResult = 0) noexcept {
    if (!KODI::UTILS::FlightRecorderIsEnabled())
      return;
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT,
        decision == VulkanRuntimePqPresentationGraphStatus::FAILED ||
                decision == VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT
            ? KODI::UTILS::FlightEvent::REJECT
            : KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(decision), 286,
        {invocation, m_output ? m_output->CandidateIdentity().value : 0,
         m_output ? m_output->RuntimeGeneration() : 0,
         source ? source->epoch : 0, source ? source->sequence : 0,
         source ? source->timelineGeneration : 0,
         ticket ? ticket->identity.value : 0, permit ? permit->identity.value : 0,
         targetGeneration,
         m_executor ? static_cast<uint64_t>(m_executor->State()) : 0,
         executorResult, m_wayland && m_wayland->Target().IsReady()});
  };
  if (KODI::UTILS::FlightRecorderIsEnabled())
  {
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::SELECT,
        0, 254,
        {invocation, m_output ? m_output->CandidateIdentity().value : 0,
         m_output ? m_output->RuntimeGeneration() : 0,
         source ? source->epoch : 0, source ? source->sequence : 0,
         source ? source->timelineGeneration : 0,
         ticket ? ticket->identity.value : 0, currentOutput ? currentOutput->publicationGeneration : 0,
         currentOutput ? currentOutput->view.handle.slot : 0,
         currentOutput ? currentOutput->view.handle.slotGeneration : 0,
         currentOutput ? currentOutput->view.handle.targetGeneration : 0,
         permit ? permit->identity.value : 0});
    if (permitCallbacks.diagnosticWsiDecisionIdentity != 0)
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::STATE,
          1, 297,
          {permitCallbacks.diagnosticWsiDecisionIdentity, invocation,
           permit ? permit->identity.value : 0, permit ? permit->feedbackId : 0,
           m_output ? m_output->CandidateIdentity().value : 0,
           m_output ? m_output->RuntimeGeneration() : 0,
           source ? source->epoch : 0, source ? source->sequence : 0,
           source ? source->timelineGeneration : 0,
           ticket ? ticket->identity.value : 0,
           currentOutput ? currentOutput->publicationGeneration : 0,
           targetGeneration});
  }
  if (!m_foundation || !m_wayland || !m_output || m_identity !=
          m_foundation->Device().ExecutionContext())
  {
    const auto reason = !m_foundation ? Invalid::FOUNDATION_MISSING :
                        !m_wayland ? Invalid::WAYLAND_MISSING :
                        !m_output ? Invalid::OUTPUT_GRAPH_MISSING : Invalid::EXECUTION_CONTEXT_MISMATCH;
    if (KODI::UTILS::FlightRecorderIsEnabled())
      KODI::UTILS::RecordFlightEvent(
          KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
          static_cast<uint16_t>(reason), 255,
          {invocation, m_output ? m_output->CandidateIdentity().value : 0,
           m_output ? m_output->RuntimeGeneration() : 0,
           currentOutput && source ? source->epoch : 0,
           currentOutput && source ? source->sequence : 0,
           currentOutput && source ? source->timelineGeneration : 0,
           ticket ? ticket->identity.value : 0, permit ? permit->identity.value : 0,
           m_identity.contextGeneration,
           m_foundation && m_foundation->HasDevice()
               ? m_foundation->Device().ExecutionContext().contextGeneration : 0,
           static_cast<uint64_t>(m_executor != nullptr), 0});
    return VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT;
  }
  if (!m_wayland->Target().IsReady())
  {
    recordDecision(VulkanRuntimePqPresentationGraphStatus::TARGET_NOT_READY);
    return VulkanRuntimePqPresentationGraphStatus::TARGET_NOT_READY;
  }

  // A contained request that has released its image and source owns nothing more. Retire it
  // here so this invocation can present the current publication instead of re-driving a dead
  // request (which otherwise keeps HasOutstandingOwnership() true forever and stops all PQ
  // presentation, including the runtime's quiescence at stop/shutdown).
  ReleaseInertExecutor();

  if (!m_executor)
  {
    if (!m_firstCandidateVideoOutput && m_firstCandidateVideoOutputIdentity)
    {
      recordDecision(VulkanRuntimePqPresentationGraphStatus::NO_COMPLETED_OUTPUT);
      return VulkanRuntimePqPresentationGraphStatus::NO_COMPLETED_OUTPUT;
    }
    if (currentOutput && currentOutput->videoSourceIdentity && !permit)
    {
      if (KODI::UTILS::FlightRecorderIsEnabled())
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
            static_cast<uint16_t>(Invalid::VIDEO_OUTPUT_WITHOUT_PERMIT), 255,
            {invocation, currentOutput->videoSourceIdentity->epoch,
             currentOutput->videoSourceIdentity->sequence,
             currentOutput->videoSourceIdentity->timelineGeneration,
             currentOutput->workTicket ? currentOutput->workTicket->identity.value : 0,
             currentOutput->publicationGeneration, currentOutput->view.handle.slot,
             currentOutput->view.handle.slotGeneration, currentOutput->view.handle.targetGeneration,
             0, currentOutput->candidate.value, currentOutput->runtimeGeneration});
      return VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT;
    }
    auto output = m_firstCandidateVideoOutput
                      ? std::optional<VulkanCompletedPqOutput>{
                            std::move(m_firstCandidateVideoOutput)}
                      : m_output->Publication().Take();
    m_firstCandidateVideoOutput.reset();
    if (!output)
    {
      recordDecision(VulkanRuntimePqPresentationGraphStatus::NO_COMPLETED_OUTPUT);
      return VulkanRuntimePqPresentationGraphStatus::NO_COMPLETED_OUTPUT;
    }
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::OUTPUT_SLOT, KODI::UTILS::FlightEvent::SELECT, 1, 206,
        {output->videoSourceIdentity ? output->videoSourceIdentity->epoch : 0,
         output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0,
         output->videoSourceIdentity ? output->videoSourceIdentity->timelineGeneration : 0,
         output->view.handle.poolGeneration, output->view.handle.slot,
         output->view.handle.slotGeneration, output->view.handle.targetGeneration,
         output->candidate.value, output->runtimeGeneration,
         output->executionContext.contextGeneration, output->completion.timelineValue,
         output->outputTransformGeneration});
    auto* swapchain = m_wayland->Target().Swapchain();
    auto* lifecycle = m_wayland->Target().Lifecycle();
    if (!swapchain || !lifecycle)
    {
      const auto reason = !swapchain ? Invalid::SWAPCHAIN_MISSING : Invalid::LIFECYCLE_MISSING;
      if (KODI::UTILS::FlightRecorderIsEnabled())
        KODI::UTILS::RecordFlightEvent(
            KODI::UTILS::FlightComponent::WAYLAND_PRESENT, KODI::UTILS::FlightEvent::REJECT,
            static_cast<uint16_t>(reason), 255,
            {invocation, output->videoSourceIdentity ? output->videoSourceIdentity->epoch : 0,
             output->videoSourceIdentity ? output->videoSourceIdentity->sequence : 0,
             output->videoSourceIdentity ? output->videoSourceIdentity->timelineGeneration : 0,
             output->workTicket ? output->workTicket->identity.value : 0,
             output->publicationGeneration, output->view.handle.slot,
             output->view.handle.slotGeneration, output->view.handle.targetGeneration,
             m_wayland->Target().IsReady(), swapchain != nullptr, lifecycle != nullptr});
      return VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT;
    }
    m_executor = std::make_unique<VulkanPqWaylandPresentationExecutor>(
        std::move(*output), m_wayland->Realization(), *swapchain, *lifecycle,
        m_foundation->Commands(), m_foundation->Completion(),
        m_foundation->Device().QueueAuthority(),
        VulkanQueueCoordinate{m_foundation->Device().PresentFamily(), 0}, m_identity,
        m_output->CandidateIdentity(), m_output->RuntimeGeneration(), m_api,
        std::move(permit), permitCallbacks);
    m_executor->SetCommandOrigin(m_commandOrigin);
  }

  const bool acceptedVideo = AcceptedVideoAcquireOutput() != nullptr;
  const bool continueAccepted = acceptedVideo && permit && m_executor->Permit() == permit &&
                                presentationFeedbackId == permit->feedbackId &&
                                ObserveAcceptedVideoAcquireReady();
  if (!continueAccepted &&
      (acceptedVideo || (m_executor->HasNativeFeedbackOwner() &&
                         (m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_PENDING ||
                          m_executor->IsWaitingForPresentRelease()))))
  {
    recordDecision(VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE);
    return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
  }

  // An accepted acquire must keep the identity and owner that admitted it. A retry
  // before any image was acquired may supply a fresh reservation (video keeps its permit ID).
  if (!continueAccepted && m_executor->State() == VulkanWaylandPresentationStatus::COMPLETE &&
      !m_executor->IsWaitingForPresentRelease())
  {
    m_executor->SetPresentationFeedbackIdentity(presentationFeedbackId);
    m_executor->SetNativeFeedbackOwner(feedbackOwner);
  }
  else if (!m_executor->HasNativeFeedbackOwner() && !feedbackOwner.beginIssue)
    m_executor->SetPresentationFeedbackIdentity(presentationFeedbackId);

  if (m_executor->State() == VulkanWaylandPresentationStatus::PENDING)
  {
    recordDecision(VulkanRuntimePqPresentationGraphStatus::PENDING,
                   static_cast<uint64_t>(VulkanWaylandPresentationStatus::PENDING));
    return VulkanRuntimePqPresentationGraphStatus::PENDING;
  }

  const auto result = m_executor->Execute(semaphoreIndex, timeoutNanoseconds,
                                          nativePresentOperation, beforeNativePresent);
  CaptureFirstCandidatePresentOperation();
  if (result == VulkanWaylandPresentationStatus::SUCCESS ||
      result == VulkanWaylandPresentationStatus::ACQUIRE_SUBOPTIMAL)
  {
    recordDecision(VulkanRuntimePqPresentationGraphStatus::SUBMITTED,
                   static_cast<uint64_t>(result));
    return VulkanRuntimePqPresentationGraphStatus::SUBMITTED;
  }
  if (result == VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED)
  {
    m_executor.reset();
    static_cast<void>(RetireUnsubmittedFirstCandidateVideoOutput());
    recordDecision(VulkanRuntimePqPresentationGraphStatus::CANCELLED,
                   static_cast<uint64_t>(result));
    return VulkanRuntimePqPresentationGraphStatus::CANCELLED;
  }
  if (result == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
      result == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED)
  {
    recordDecision(VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE,
                   static_cast<uint64_t>(result));
    return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
  }
  if (result == VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY ||
      result == VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT)
  {
    recordDecision(VulkanRuntimePqPresentationGraphStatus::NO_IMAGE_AVAILABLE,
                   static_cast<uint64_t>(result));
    return VulkanRuntimePqPresentationGraphStatus::NO_IMAGE_AVAILABLE;
  }
  if (result == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
  {
    recordDecision(VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE,
                   static_cast<uint64_t>(result));
    return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
  }
  if (result == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING)
  {
    recordDecision(VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE,
                   static_cast<uint64_t>(result));
    return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
  }
  if ((result == VulkanWaylandPresentationStatus::ACQUIRE_OUT_OF_DATE ||
       result == VulkanWaylandPresentationStatus::ACQUIRE_SURFACE_LOST ||
       result == VulkanWaylandPresentationStatus::ACQUIRE_DEVICE_LOST) &&
      m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED)
  {
    m_executor.reset();
    static_cast<void>(RetireUnsubmittedFirstCandidateVideoOutput());
  }
  // Preserve the underlying WSI result even when performance recording is off.
  // The owner may poison the surface after a marshalled description, so this
  // error is necessary to separate acquire, submission and presentation failures.
  CLog::Log(LOGERROR, "VULKAN-PQ-NATIVE-FAIL status={} feedback={} nativeOperation={}",
            static_cast<int>(result), presentationFeedbackId,
            nativePresentOperation && nativePresentOperation->has_value());
  recordDecision(VulkanRuntimePqPresentationGraphStatus::FAILED,
                 static_cast<uint64_t>(result));
  return VulkanRuntimePqPresentationGraphStatus::FAILED;
}

bool VulkanRuntimePqPresentationGraph::CanAcceptDirect() const noexcept
{
  if (!m_foundation || !m_wayland || !m_output || m_executor || m_directExecutor ||
      m_pendingCopy || m_pendingAcquirePermit || m_pendingCopyBusy ||
      m_firstCandidateVideoOutput || m_firstCandidateVideoOutputIdentity ||
      m_firstCandidateVideoWorkTicket || m_firstCandidateVideoRetentionLeaseIdentity ||
      m_firstCandidateVideoPresentOperation || m_firstCandidateVideoOutputPromoted ||
      m_firstCandidateVideoCancellationStarted || m_discardedFirstOutputRetirement ||
      m_output->HasOutstandingOwnership() || !m_foundation->HasDevice() ||
      !m_foundation->CompletionIfPresent() || !m_wayland->Target().IsReady() ||
      m_wayland->PreparedGamescopePqAuthority())
    return false;
  const auto& target = m_wayland->Target();
  const auto* swapchain = target.Swapchain();
  return swapchain && target.Lifecycle() && target.Identity().executionContext == m_identity &&
         swapchain->ExecutionContext() == m_identity &&
         swapchain->Generation() == target.Identity().swapchainGeneration &&
         swapchain->Format() == m_output->Format() &&
         swapchain->Extent().width == m_output->Extent().width &&
         swapchain->Extent().height == m_output->Extent().height &&
         swapchain->PresentationContract().IsDirectHdrStorage(
             swapchain->Format(), swapchain->ColorSpace()) &&
         swapchain->Format() == m_wayland->Realization().format &&
         (swapchain->PresentationContract().signal == VulkanWaylandPresentationSignal::HDR_LINEAR) ==
             m_wayland->Realization().IsLinearHdrStorage() &&
         swapchain->PresentationContract().requiredImageUsage == VULKAN_WAYLAND_RENDERABLE_IMAGE_USAGE &&
         swapchain->AcquiredImageReleaseEnabled() && swapchain->HostObservableAcquireEnabled();
}

std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
VulkanRuntimePqPresentationGraph::SubmittedPredecessorForDirectPreparation(
    const KODI::VIDEO::VideoPresentationWorkTicket& successor) const noexcept
{
  using KODI::VIDEO::VideoPresentationWorkTicket;
  if (!successor.IsValid() || !m_wayland || !IsPending() || HasPendingAcquire() ||
      m_pendingCopyBusy || m_firstCandidateVideoOutput || m_firstCandidateVideoOutputIdentity)
    return std::nullopt;

  std::optional<VideoPresentationWorkTicket> predecessor;
  if (m_directExecutor)
  {
    const auto* output = m_directExecutor->SubmittedDirectVideoOutput();
    if (output && m_submittedDirectRpuEvidence && m_submittedDirectRpuEvidence->IsValid() &&
        m_submittedDirectRpuEvidence->directOutput == std::optional{*output})
      predecessor = m_submittedDirectRpuEvidence->workTicket;
  }
  else if (m_pendingCopy)
  {
    // An attempted issue alone is not an enqueued presentation. The existing
    // WSI record must still name the same acquisition and accepted GPU copy.
    const auto& copy = *m_pendingCopy;
    const auto* lifecycle = m_wayland->Target().Lifecycle();
    const auto* record = lifecycle ? lifecycle->Record(copy.acquired.index) : nullptr;
    if (copy.status == VulkanPendingPqNativeCopyStatus::SUBMITTED &&
        copy.nativeIssueAttempted && copy.permit && copy.permit->IsValid() &&
        copy.accepted.IsValid() && copy.presentationCompletion.IsValid() &&
        !copy.permit->output.fieldOutputOperation && copy.acquired.IsValid() &&
        record && record->swapchainGeneration == copy.acquired.swapchainGeneration &&
        record->imageGeneration == copy.acquired.imageGeneration &&
        record->acquireSerial == copy.acquired.acquireSerial &&
        record->completion == copy.presentationCompletion &&
        record->presentOperation &&
        record->presentOperation->enqueue == VulkanWaylandPresentEnqueueDisposition::ENQUEUED)
      predecessor = copy.permit->workTicket;
  }
  else if (const auto evidence = SubmittedRpuEvidence();
           evidence && evidence->IsValid() && !evidence->fieldOutputOperation)
    predecessor = evidence->workTicket;

  if (!predecessor || !predecessor->IsValid() ||
      predecessor->identity.value >= successor.identity.value ||
      predecessor->source.epoch != successor.source.epoch ||
      predecessor->source.sequence >= successor.source.sequence)
    return std::nullopt;

  // Match every execution, scheduler, target and policy generation. Only the
  // per-picture identity and slot incarnation may advance.
  auto lineage = successor;
  lineage.identity.value = predecessor->identity.value;
  lineage.source = predecessor->source;
  lineage.handle = predecessor->handle;
  return lineage == *predecessor ? predecessor : std::nullopt;
}

VulkanRuntimePqPresentationGraphStatus VulkanRuntimePqPresentationGraph::PresentDirect(
    const VulkanWaylandAcquiredImage& acquired,
    const VulkanGpuCompletionDependency& writerCompletion,
    const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
    uint64_t outputTransformGeneration,
    const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>&
        linearDescription,
    KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks,
    uint64_t presentationFeedbackId,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation,
    std::optional<bool> qualifiedRpuRenderInputAttached) noexcept
{
  using Status = VulkanRuntimePqPresentationGraphStatus;
  using Native = VulkanWaylandPresentationStatus;
  if (nativePresentOperation)
    nativePresentOperation->reset();
  if (m_executor || m_directExecutor)
    return Status::PENDING;
  if (!CanAcceptDirect() || !ticket.IsValid() || !acquired.IsValid() ||
      !outputTransformGeneration || !writerCompletion.IsValid() || !linearDescription ||
      !presentationFeedbackId || !beforeNativePresent || !feedbackOwner.beginIssue)
    return Status::INVALID_INPUT;
  auto& target = m_wayland->Target();
  const auto& identity = target.Identity();
  if (ticket.runtimeOwnerIdentity != m_output->CandidateIdentity().value ||
      ticket.runtimeGeneration != m_output->RuntimeGeneration() ||
      ticket.executionContextGeneration != m_identity.contextGeneration ||
      ticket.presentationTargetGeneration != identity.presentationGeneration ||
      ticket.presentationTargetIdentity.surface != identity.surface ||
      ticket.presentationTargetIdentity.drawable != identity.drawable ||
      acquired.swapchainGeneration != identity.swapchainGeneration)
    return Status::INVALID_INPUT;
  m_directExecutor = std::make_unique<VulkanWaylandPresentationExecutor>(
      *target.Swapchain(), *target.Lifecycle(), m_foundation->Commands(),
      m_foundation->Completion(), m_foundation->Device().QueueAuthority(),
      VulkanQueueCoordinate{m_foundation->Device().PresentFamily(), 0}, m_identity);
  m_directExecutor->SetCommandOrigin(m_commandOrigin);
  m_directExecutor->SetPresentationFeedbackIdentity(presentationFeedbackId);
  m_directExecutor->SetNativeFeedbackOwner(feedbackOwner);
  m_directExecutor->SetVideoPresentationAuthority(std::nullopt, permitCallbacks);
  const auto status = m_directExecutor->ExecuteDirect(acquired, writerCompletion, ticket,
      outputTransformGeneration, beforeNativePresent, nativePresentOperation, linearDescription);
  if (status == Native::SUCCESS || status == Native::ACQUIRE_SUBOPTIMAL)
  {
    if (const auto* output = m_directExecutor->SubmittedDirectVideoOutput())
      m_submittedDirectRpuEvidence = MakeVulkanPqDirectPresentationRpuEvidence(
          ticket, *output, m_identity, presentationFeedbackId, qualifiedRpuRenderInputAttached);
    return Status::SUBMITTED;
  }
  // On pre-issue rejection the preparation owner keeps the claim. On uncertain issue
  // the executor remains the reconciliation owner, even when the call reported failure.
  if (!m_directExecutor->IsPending())
    m_directExecutor.reset();
  return status == Native::INVALID_INPUT ? Status::INVALID_INPUT : Status::FAILED;
}

VulkanRuntimePqPresentationGraphStatus VulkanRuntimePqPresentationGraph::PresentNativeGui(
    const VulkanWaylandAcquiredImage& acquired,
    VulkanGuiTargetPool& guiPool, VulkanGuiCompletedTargetLease& lease,
    const VulkanGuiCurrentContentIdentity& content,
    const VulkanFusedOutputPipelineResult& pipeline,
    std::unique_ptr<VulkanCompositionDescriptorSet>& descriptor,
    VulkanFusedOutputRecordRequest draw,
    const std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>& description,
    uint64_t presentationFeedbackId,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation) noexcept
{
  using Status = VulkanRuntimePqPresentationGraphStatus;
  using Native = VulkanWaylandPresentationStatus;
  if (nativePresentOperation)
    nativePresentOperation->reset();
  if (m_executor || m_directExecutor)
    return Status::PENDING;
  if (!CanAcceptDirect() || !acquired.IsValid() || !acquired.acquireSerial || !description ||
      !presentationFeedbackId || !beforeNativePresent || !feedbackOwner.beginIssue ||
      draw.compositionMode != VulkanCompositionMode::GUI_ONLY || !draw.transform.IsValid() ||
      !draw.transform.nativePqPolicy ||
      !m_output->MatchesNativeGuiSource(guiPool, *draw.transform.nativePqPolicy) ||
      &pipeline != &m_output->GuiOnlyFusedPipeline())
    return Status::INVALID_INPUT;
  auto& target = m_wayland->Target();
  const auto& identity = target.Identity();
  const auto snapshot = description->GetSnapshot();
  if (snapshot.identity.runtimeCandidate != m_output->CandidateIdentity() ||
      snapshot.identity.runtimeGeneration != m_output->RuntimeGeneration() ||
      snapshot.identity.outputPolicy != *draw.transform.nativePqPolicy ||
      snapshot.identity.surface != identity.surface || snapshot.identity.drawable != identity.drawable ||
      acquired.swapchainGeneration != identity.swapchainGeneration ||
      target.Swapchain()->HasActiveDirectWrappers())
    return Status::INVALID_INPUT;
  m_directExecutor = std::make_unique<VulkanWaylandPresentationExecutor>(
      *target.Swapchain(), *target.Lifecycle(), m_foundation->Commands(),
      m_foundation->Completion(), m_foundation->Device().QueueAuthority(),
      VulkanQueueCoordinate{m_foundation->Device().PresentFamily(), 0}, m_identity);
  m_directExecutor->SetCommandOrigin(m_commandOrigin);
  m_directExecutor->SetPresentationFeedbackIdentity(presentationFeedbackId);
  m_directExecutor->SetNativeFeedbackOwner(feedbackOwner);
  const auto status = m_directExecutor->ExecuteNativeGui(acquired, guiPool, lease, content,
      pipeline, descriptor, draw, beforeNativePresent, nativePresentOperation, description);
  if (status == Native::SUCCESS || status == Native::ACQUIRE_SUBOPTIMAL)
    return Status::SUBMITTED;
  if (!m_directExecutor->IsPending())
    m_directExecutor.reset();
  return status == Native::INVALID_INPUT ? Status::INVALID_INPUT : Status::FAILED;
}

bool VulkanRuntimePqPresentationGraph::ObservePendingOutputAcquireReady() noexcept
{
  if (!m_pendingAcquirePermit || m_pendingAcquireCancelling || m_pendingCopyBusy ||
      !m_pendingAcquireImage.IsValid() || !SupportsPendingOutputAcquire())
    return false;
  auto& target = m_wayland->Target();
  auto* swapchain = target.Swapchain();
  auto* lifecycle = target.Lifecycle();
  if (!swapchain || !lifecycle)
    return false;
  m_pendingCopyBusy = true;
  const auto status = lifecycle->ResumeAcquiredImage(*swapchain, m_pendingAcquireImage);
  m_pendingCopyBusy = false;
  return status == VulkanWaylandFrameStatus::SUCCESS;
}

bool VulkanRuntimePqPresentationGraph::SupportsPendingOutputAcquire() const noexcept
{
  if (!m_wayland || !m_wayland->Target().IsReady() || m_directExecutor ||
      m_wayland->Realization().IsLinearHdrStorage() ||
      m_wayland->Realization().format != VK_FORMAT_A2B10G10R10_UNORM_PACK32)
    return false;
  const auto* swapchain = m_wayland->Target().Swapchain();
  const auto* lifecycle = m_wayland->Target().Lifecycle();
  return swapchain && lifecycle &&
         swapchain->Format() == m_wayland->Realization().format &&
         swapchain->PresentationContract() ==
             MakeVulkanWaylandPresentationFormatContract(m_wayland->Realization()) &&
         swapchain->HostObservableAcquireEnabled() &&
         swapchain->PresentFenceEnabled() && swapchain->AcquiredImageReleaseEnabled() &&
         lifecycle->CanCancelExactUnsubmittedAcquire(m_pendingAcquireImage);
}

VulkanWaylandFrameStatus VulkanRuntimePqPresentationGraph::AcquirePendingOutputImage(
    VulkanRuntimeFrameCoordinator& coordinator,
    const VulkanPendingFusedVideoOutputRead& binding,
    const KODI::VIDEO::VideoPresentationPermit& permit,
    const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
    VulkanWaylandAcquiredImage& acquired) noexcept
{
  acquired = {};
  if (m_pendingCopyBusy || m_pendingCopy || m_executor || m_directExecutor ||
      m_firstCandidateVideoOutput ||
      m_firstCandidateVideoOutputIdentity || m_discardedFirstOutputRetirement ||
      m_pendingAcquireCancelling || !m_foundation || !m_wayland || !m_output ||
      !m_wayland->Target().IsReady() || !permit.IsValid() || !binding.pq ||
      permit.workTicket != binding.ticket || permit.outputRetentionLeaseIdentity ||
      permit.output.fieldOutputOperation ||
      permit.runtimeOwnerIdentity != m_output->CandidateIdentity().value ||
      permit.runtimeGeneration != m_output->RuntimeGeneration() ||
      binding.handle.executionContext != m_identity ||
      m_output->Publication().Current() ||
      m_output->Publication().ReservedIdentity() != std::optional{permit.output} ||
      coordinator.ObservePendingVideoOutputRead(binding.ticket) != std::optional{binding} ||
      !callbacks.context || !callbacks.validateIssue || !callbacks.cancelIssue ||
      !callbacks.beginIssue || !callbacks.finishIssue ||
      (m_pendingAcquirePermit &&
       (*m_pendingAcquirePermit != permit ||
        m_pendingAcquireCallbacks.context != callbacks.context ||
        m_pendingAcquireCallbacks.beginIssue != callbacks.beginIssue ||
        m_pendingAcquireCallbacks.finishIssue != callbacks.finishIssue ||
        m_pendingAcquireCallbacks.validateIssue != callbacks.validateIssue ||
        m_pendingAcquireCallbacks.cancelIssue != callbacks.cancelIssue)))
    return VulkanWaylandFrameStatus::INVALID_REQUEST;
  auto* swapchain = m_wayland->Target().Swapchain();
  auto* lifecycle = m_wayland->Target().Lifecycle();
  // Limit early acquire to the host-observable, explicitly releasable WSI path.
  // Never adopt an acquisition belonging to an unrelated request.
  if (!SupportsPendingOutputAcquire())
    return VulkanWaylandFrameStatus::INVALID_REQUEST;
  m_pendingCopyBusy = true;
  const bool existing = m_pendingAcquirePermit.has_value();
  m_pendingAcquirePermit = permit;
  m_pendingAcquireCallbacks = callbacks;
  if (!callbacks.validateIssue(callbacks.context, permit) ||
      coordinator.ObservePendingVideoOutputRead(binding.ticket) != std::optional{binding} ||
      m_output->Publication().ReservedIdentity() != std::optional{permit.output})
  {
    if (!existing)
    {
      m_pendingAcquirePermit.reset();
      m_pendingAcquireCallbacks = {};
    }
    m_pendingCopyBusy = false;
    return VulkanWaylandFrameStatus::INVALID_REQUEST;
  }
  const auto status = existing
      ? lifecycle->ResumeAcquiredImage(*swapchain, m_pendingAcquireImage)
      : lifecycle->Acquire(*swapchain, 0, 0, m_pendingAcquireImage,
                           callbacks.diagnosticWsiDecisionIdentity);
  acquired = m_pendingAcquireImage;
  if (!m_pendingAcquireImage.IsValid())
  {
    m_pendingAcquirePermit.reset();
    m_pendingAcquireCallbacks = {};
  }
  m_pendingCopyBusy = false;
  return status;
}

VulkanPendingPqNativeCopyStatus VulkanRuntimePqPresentationGraph::SubmitPendingOutputCopy(
    VulkanRuntimeFrameCoordinator& coordinator,
    const VulkanPendingFusedVideoOutputRead& binding,
    const KODI::VIDEO::VideoPresentationPermit& permit,
    const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
    const VulkanWaylandAcquiredImage& acquired) noexcept
{
  if (m_pendingCopyBusy || m_pendingCopy || m_executor || m_directExecutor ||
      m_firstCandidateVideoOutput ||
      m_firstCandidateVideoOutputIdentity || m_discardedFirstOutputRetirement ||
      m_pendingAcquireCancelling ||
      (m_pendingAcquirePermit && (*m_pendingAcquirePermit != permit ||
          m_pendingAcquireImage != acquired || m_pendingAcquireCallbacks.context != callbacks.context ||
        m_pendingAcquireCallbacks.beginIssue != callbacks.beginIssue ||
        m_pendingAcquireCallbacks.finishIssue != callbacks.finishIssue ||
          m_pendingAcquireCallbacks.validateIssue != callbacks.validateIssue ||
          m_pendingAcquireCallbacks.cancelIssue != callbacks.cancelIssue)) ||
      !m_foundation || !m_wayland || !m_output || !m_wayland->Target().IsReady() ||
      !permit.IsValid() || permit.workTicket != binding.ticket ||
      permit.runtimeOwnerIdentity != m_output->CandidateIdentity().value ||
      permit.runtimeGeneration != m_output->RuntimeGeneration() ||
      binding.handle.executionContext != m_identity ||
      m_output->Publication().Current() ||
      m_output->Publication().ReservedIdentity() != std::optional{permit.output})
    return VulkanPendingPqNativeCopyStatus::REJECTED;
  auto* swapchain = m_wayland->Target().Swapchain();
  auto* lifecycle = m_wayland->Target().Lifecycle();
  if (!swapchain || !lifecycle)
    return VulkanPendingPqNativeCopyStatus::REJECTED;

  // Reserve the graph slot before invoking callbacks. Neither reentrant normal
  // presentation nor reconciliation may consume a half-constructed receipt.
  m_pendingCopy.emplace();
  m_pendingCopyBusy = true;
  m_pendingCopy = SubmitPendingPqNativeCopy(
      coordinator, binding, permit, callbacks, m_wayland->Realization(), *swapchain,
      *lifecycle, acquired, m_foundation->Commands(), m_foundation->Completion(),
      m_api, m_commandOrigin);
  m_pendingCopyBusy = false;
  const auto status = m_pendingCopy->status;
  if (status == VulkanPendingPqNativeCopyStatus::REJECTED)
    m_pendingCopy.reset();
  else
  {
    // Transfer the graph's pre-submit acquire only after queue acceptance or containment.
    m_pendingAcquirePermit.reset();
    m_pendingAcquireCallbacks = {};
    m_pendingAcquireImage = {};
  }
  return status;
}

VulkanWaylandPresentationStatus VulkanRuntimePqPresentationGraph::IssuePendingOutputCopy(
    const KODI::VIDEO::VideoPresentationPermit& permit,
    const KODI::VIDEO::VideoPresentationPermitCallbacks& callbacks,
    const VulkanWaylandAcquiredImage& acquired,
    VulkanWaylandPresentOperation& operation,
    const VulkanWaylandNativeFeedbackOwner& feedbackOwner,
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent) noexcept
{
  operation = {};
  if (!m_pendingCopy || m_pendingCopyBusy || !m_foundation || !m_wayland)
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  auto* swapchain = m_wayland->Target().Swapchain();
  auto* lifecycle = m_wayland->Target().Lifecycle();
  if (!swapchain || !lifecycle)
    return VulkanWaylandPresentationStatus::INVALID_INPUT;
  auto& device = m_foundation->Device();
  m_pendingCopyBusy = true;
  const auto status = IssuePendingPqNativeCopy(*m_pendingCopy, permit, callbacks, *swapchain,
      *lifecycle, device.QueueAuthority(), {device.PresentFamily(), 0}, acquired,
      operation, feedbackOwner, beforeNativePresent);
  m_pendingCopyBusy = false;
  return status;
}

VulkanRuntimePqPresentationGraphStatus
VulkanRuntimePqPresentationGraph::ReconcilePendingOutputCopy() noexcept
{
  auto& copy = *m_pendingCopy;
  // No implicit issue or cancellation. Unknown submission evidence remains
  // contained, with its recording and WSI acquire still graph-owned.
  if (m_pendingCopyBusy || copy.status != VulkanPendingPqNativeCopyStatus::SUBMITTED ||
      !copy.nativeIssueAttempted || !m_foundation || !m_wayland)
    return VulkanRuntimePqPresentationGraphStatus::PENDING;
  auto* swapchain = m_wayland->Target().Swapchain();
  auto* lifecycle = m_wayland->Target().Lifecycle();
  if (!swapchain || !lifecycle || !copy.accepted.IsValid() ||
      !copy.acquired.IsValid() || copy.acquired.swapchainGeneration != swapchain->Generation() ||
      copy.recording.executionContext != m_identity ||
      swapchain->ExecutionContext() != m_identity)
    return VulkanRuntimePqPresentationGraphStatus::PENDING;
  const auto* record = lifecycle->Record(copy.acquired.index);
  if (!record || record->swapchainGeneration != copy.acquired.swapchainGeneration ||
      record->imageGeneration != copy.acquired.imageGeneration ||
      record->completion != copy.presentationCompletion)
    return VulkanRuntimePqPresentationGraphStatus::PENDING;
  if (!m_pendingCopyCommandSettled)
  {
    if (m_foundation->Commands().Poll(copy.recording, m_identity) !=
        VulkanCommandPollStatus::COMPLETE)
      return VulkanRuntimePqPresentationGraphStatus::PENDING;
    m_pendingCopyCommandSettled = true;
  }
  // This only settles GPU-copy ownership. A queued or uncertain native present
  // remains under the WSI lifecycle's own release authority. A never-enqueued
  // image must actually be returned to WSI, even if that requires another pass.
  if (lifecycle->CompleteSubmission(*swapchain, copy.acquired) != VulkanWaylandFrameStatus::SUCCESS)
    return VulkanRuntimePqPresentationGraphStatus::PENDING;
  m_pendingCopy.reset();
  m_pendingCopyCommandSettled = false;
  return VulkanRuntimePqPresentationGraphStatus::COMPLETE;
}

VulkanRuntimePqPresentationGraphStatus VulkanRuntimePqPresentationGraph::Reconcile(
    const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
        beforeNativePresent,
    std::optional<VulkanWaylandPresentOperation>* nativePresentOperation) noexcept
{
  if (nativePresentOperation)
    nativePresentOperation->reset();
  if (m_directExecutor)
  {
    const auto status = m_directExecutor->Reconcile();
    if (m_directExecutor->IsPending())
      return VulkanRuntimePqPresentationGraphStatus::PENDING;
    m_directExecutor.reset();
    m_submittedDirectRpuEvidence.reset();
    return status == VulkanWaylandPresentationStatus::COMPLETE
               ? VulkanRuntimePqPresentationGraphStatus::COMPLETE
               : VulkanRuntimePqPresentationGraphStatus::FAILED;
  }
  if (m_pendingCopy)
    return ReconcilePendingOutputCopy();
  if (m_pendingAcquirePermit)
  {
    if (m_pendingCopyBusy)
      return VulkanRuntimePqPresentationGraphStatus::PENDING;
    if (m_pendingAcquireCancelling)
      return CancelPendingAcquire();
    // The independent presenter may be unavailable during pause, seek or a
    // replacement. Ordinary reconciliation can retire stale unissued ownership,
    // but cannot issue native presentation on its behalf.
    const auto permit = *m_pendingAcquirePermit;
    m_pendingCopyBusy = true;
    const bool current = m_output && !m_output->Publication().Current() &&
        m_output->Publication().ReservedIdentity() == std::optional{permit.output} &&
        m_pendingAcquireCallbacks.context && m_pendingAcquireCallbacks.validateIssue &&
        m_pendingAcquireCallbacks.validateIssue(m_pendingAcquireCallbacks.context, permit);
    m_pendingCopyBusy = false;
    return current ? VulkanRuntimePqPresentationGraphStatus::PENDING : CancelPendingAcquire();
  }
  if (!m_executor)
    return VulkanRuntimePqPresentationGraphStatus::COMPLETE;
  if (ReleaseInertExecutor())
    return VulkanRuntimePqPresentationGraphStatus::FAILED;
  if (m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED)
  {
    m_executor.reset();
    static_cast<void>(RetireUnsubmittedFirstCandidateVideoOutput());
    return VulkanRuntimePqPresentationGraphStatus::COMPLETE;
  }
  if (m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED)
    return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
  if (m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING)
  {
    const auto status = m_executor->Reconcile(beforeNativePresent, nativePresentOperation);
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
        status == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED)
      return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED)
    {
      m_executor.reset();
      static_cast<void>(RetireUnsubmittedFirstCandidateVideoOutput());
      return VulkanRuntimePqPresentationGraphStatus::COMPLETE;
    }
    return VulkanRuntimePqPresentationGraphStatus::FAILED;
  }
  if (m_executor->IsWaitingForPresentRelease())
  {
    const auto status = m_executor->Reconcile(beforeNativePresent, nativePresentOperation);
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_PENDING)
      return VulkanRuntimePqPresentationGraphStatus::PENDING;
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PRESENT_RELEASE_READY)
      return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
    return VulkanRuntimePqPresentationGraphStatus::FAILED;
  }
  if (m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
  {
    const auto status = m_executor->Reconcile(beforeNativePresent, nativePresentOperation);
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED)
    {
      m_executor.reset();
      static_cast<void>(RetireUnsubmittedFirstCandidateVideoOutput());
      return VulkanRuntimePqPresentationGraphStatus::COMPLETE;
    }
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
        status == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED)
      return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_NOT_READY ||
        status == VulkanWaylandPresentationStatus::ACQUIRE_TIMEOUT)
    {
      return VulkanRuntimePqPresentationGraphStatus::NO_IMAGE_AVAILABLE;
    }
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_PENDING)
      return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
    if (status == VulkanWaylandPresentationStatus::PENDING ||
        status == VulkanWaylandPresentationStatus::CONTAINED)
      return VulkanRuntimePqPresentationGraphStatus::PENDING;
    return VulkanRuntimePqPresentationGraphStatus::FAILED;
  }
  if (m_executor->State() != VulkanWaylandPresentationStatus::PENDING &&
      m_executor->State() != VulkanWaylandPresentationStatus::CONTAINED)
    return VulkanRuntimePqPresentationGraphStatus::FAILED;

  const auto status = m_executor->Reconcile(beforeNativePresent, nativePresentOperation);
  if (status == VulkanWaylandPresentationStatus::PENDING ||
      status == VulkanWaylandPresentationStatus::CONTAINED)
    return VulkanRuntimePqPresentationGraphStatus::PENDING;
  if (status == VulkanWaylandPresentationStatus::COMPLETE)
  {
    m_executor.reset();
    ClearFirstCandidateVideoOutputSealIfReleased();
    return VulkanRuntimePqPresentationGraphStatus::COMPLETE;
  }
  static_cast<void>(ReleaseInertExecutor());
  return VulkanRuntimePqPresentationGraphStatus::FAILED;
}

bool VulkanRuntimePqPresentationGraph::ReleaseInertExecutor() noexcept
{
  if (!m_executor || !m_executor->HasReleasedOwnership())
    return false;
  m_executor.reset();
  return true;
}

bool VulkanRuntimePqPresentationGraph::HasOutstandingOwnership() const noexcept
{
  return m_pendingCopy.has_value() || m_pendingAcquirePermit.has_value() ||
         m_executor != nullptr || m_directExecutor != nullptr ||
         m_firstCandidateVideoOutput.has_value() ||
         m_firstCandidateVideoOutputIdentity.has_value();
}

void VulkanRuntimePqPresentationGraph::RecordShutdownOwnership(
    uint64_t runtimeOwner, uint64_t runtimeGeneration) const noexcept
{
  using KODI::UTILS::FlightComponent;
  using KODI::UTILS::FlightEvent;
  using KODI::UTILS::FlightPresentationOwnershipReason;
  if (!KODI::UTILS::FlightRecorderIsEnabled() || !m_wayland)
    return;
  if (m_directExecutor)
  {
    const auto& acquired = m_directExecutor->AcquiredImage();
    const auto* image = m_directExecutor->DiagnosticImageRecord();
    KODI::UTILS::RecordFlightEvent(
        FlightComponent::PRESENTATION_OWNERSHIP, FlightEvent::STATE,
        static_cast<uint16_t>(m_directExecutor->Status()),
        static_cast<uint16_t>(FlightPresentationOwnershipReason::EXECUTION_STATE),
        {runtimeOwner, runtimeGeneration, runtimeOwner, acquired.index, acquired.imageGeneration,
         static_cast<uint64_t>(m_directExecutor->Status()), image ? static_cast<uint64_t>(image->state) : 0,
         m_directExecutor->CompletionToken().timelineValue, m_directExecutor->Recording().instance.value,
         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(acquired.acquireFence)), 0, 0});
    return;
  }
  if (!m_executor)
    return;

  const auto* output = m_executor->CompletedSource();
  const auto& acquired = m_executor->AcquiredImage();
  const auto* swapchain = m_wayland->Target().Swapchain();
  const auto* lifecycle = m_wayland->Target().Lifecycle();
  const auto* image = lifecycle && acquired.IsValid() ? lifecycle->Record(acquired.index) : nullptr;
  const auto* operation = image && image->presentOperation ? &*image->presentOperation : nullptr;
  const auto* permit = m_executor->Permit() ? &*m_executor->Permit() : nullptr;
  const auto* ticket = output && output->workTicket ? &*output->workTicket : nullptr;
  const auto* source = output && output->videoSourceIdentity ? &*output->videoSourceIdentity : nullptr;

  KODI::UTILS::RecordFlightEvent(
      FlightComponent::PRESENTATION_OWNERSHIP, FlightEvent::STATE,
      static_cast<uint16_t>(m_executor->State()),
      static_cast<uint16_t>(FlightPresentationOwnershipReason::REQUEST),
      {runtimeOwner, runtimeGeneration, output ? output->candidate.value : 0,
       source ? source->epoch : 0, source ? source->sequence : 0,
       source ? source->timelineGeneration : 0,
       ticket ? ticket->identity.authorityGeneration : 0,
       ticket ? ticket->identity.value : 0,
       swapchain ? swapchain->SurfaceGeneration() : 0,
       swapchain ? swapchain->Generation() : 0, acquired.index, acquired.imageGeneration});
  KODI::UTILS::RecordFlightEvent(
      FlightComponent::PRESENTATION_OWNERSHIP, FlightEvent::STATE,
      static_cast<uint16_t>(m_executor->State()),
      static_cast<uint16_t>(FlightPresentationOwnershipReason::EXECUTION_STATE),
      {runtimeOwner, runtimeGeneration, output ? output->candidate.value : 0,
       acquired.index, acquired.imageGeneration,
       static_cast<uint64_t>(m_executor->State()), image ? static_cast<uint64_t>(image->state) : 0,
       m_executor->CompletionToken().timelineValue, m_executor->Recording().instance.value,
       static_cast<uint64_t>(reinterpret_cast<uintptr_t>(acquired.acquireFence)),
       permit ? permit->identity.authorityGeneration : 0,
       permit ? permit->identity.value : 0});
  KODI::UTILS::RecordFlightEvent(
      FlightComponent::PRESENTATION_OWNERSHIP, FlightEvent::STATE,
      operation ? static_cast<uint16_t>(operation->status) : 0,
      static_cast<uint16_t>(FlightPresentationOwnershipReason::OUTPUT_STATE),
      {runtimeOwner, runtimeGeneration,
       swapchain ? swapchain->Generation() : 0, acquired.index, acquired.imageGeneration,
       output ? output->view.handle.poolGeneration : 0,
       output ? output->view.handle.slot : 0,
       output ? output->view.handle.slotGeneration : 0,
       output ? output->view.handle.targetGeneration : 0,
       permit ? permit->feedbackId : 0,
       operation ? operation->identity.serial : 0,
       operation && operation->releaseFenceRequired ? uint64_t{1} : uint64_t{0}});
}

VulkanRuntimePqPresentationGraphStatus
VulkanRuntimePqPresentationGraph::CancelPendingAcquire() noexcept
{
  // Direct handoff already crossed native issue; cancellation is not reconciliation.
  if (m_directExecutor)
    return VulkanRuntimePqPresentationGraphStatus::FAILED;
  if (m_pendingCopyBusy || m_pendingCopy)
    return VulkanRuntimePqPresentationGraphStatus::FAILED; // already submitted or contained
  if (m_pendingAcquirePermit)
  {
    auto* swapchain = m_wayland ? m_wayland->Target().Swapchain() : nullptr;
    auto* lifecycle = m_wayland ? m_wayland->Target().Lifecycle() : nullptr;
    if (!swapchain || !lifecycle ||
        !lifecycle->CanCancelExactUnsubmittedAcquire(m_pendingAcquireImage))
      return VulkanRuntimePqPresentationGraphStatus::FAILED;
    m_pendingCopyBusy = true;
    if (!m_pendingAcquireCancelling)
    {
      m_pendingAcquireCancelling = true;
      m_pendingAcquireCallbacks.cancelIssue(m_pendingAcquireCallbacks.context,
                                             *m_pendingAcquirePermit);
    }
    const auto ready = lifecycle->ResumeAcquiredImage(*swapchain, m_pendingAcquireImage);
    if (ready == VulkanWaylandFrameStatus::SUCCESS &&
        lifecycle->AbandonAcquired(*swapchain, m_pendingAcquireImage) ==
            VulkanWaylandFrameStatus::SUCCESS)
    {
      m_pendingAcquirePermit.reset();
      m_pendingAcquireCallbacks = {};
      m_pendingAcquireImage = {};
      m_pendingAcquireCancelling = false;
      m_pendingCopyBusy = false;
      return VulkanRuntimePqPresentationGraphStatus::CANCELLED;
    }
    m_pendingCopyBusy = false;
    // Preserve exact native ownership if the fence or release is not proven.
    return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
  }
  const bool hasFirstCandidateSeal =
      m_firstCandidateVideoOutput || m_firstCandidateVideoOutputIdentity ||
      m_firstCandidateVideoWorkTicket || m_firstCandidateVideoRetentionLeaseIdentity ||
      m_firstCandidateVideoPresentOperation || m_firstCandidateVideoOutputPromoted ||
      m_firstCandidateVideoCancellationStarted;
  if (hasFirstCandidateSeal)
  {
    // First-candidate cancellation still requires the exact immutable seal and lease.
    if (!CanRetireUnsubmittedFirstCandidateVideoOutput())
      return VulkanRuntimePqPresentationGraphStatus::FAILED;
    m_firstCandidateVideoCancellationStarted = true;
  }
  else if (m_executor)
  {
    // Ordinary output has no first-candidate seal. Its own exact completed source and
    // executor/lifecycle authority establish whether it can be cancelled before submission.
    // Never borrow a first-candidate retention lease or retire accepted native work here.
    const auto* output = m_executor->CompletedSource();
    if (!m_output || !output || !output->IsValid() ||
        output->candidate != m_output->CandidateIdentity() ||
        output->runtimeGeneration != m_output->RuntimeGeneration() ||
        output->executionContext != m_identity || output->presentationOutputRetentionLease ||
        !m_executor->CanCancelBeforeNativeSubmission())
      return VulkanRuntimePqPresentationGraphStatus::FAILED;
  }

  if (m_executor)
  {
    const auto status = m_executor->CancelAcquireRequest();
    if (status == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING ||
        status == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_BLOCKED)
      return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
    if (status != VulkanWaylandPresentationStatus::ACQUIRE_CANCELLED)
      return VulkanRuntimePqPresentationGraphStatus::FAILED;
    m_executor.reset();
  }

  if (m_firstCandidateVideoOutput)
  {
    if (!m_firstCandidateVideoOutput->lease.IsValid())
      return VulkanRuntimePqPresentationGraphStatus::FAILED;
    // The host has already cancelled the exact presentation permit. Releasing the paired
    // retention lease is now safe because this path has proven no native submission occurred.
    m_firstCandidateVideoOutput->presentationOutputRetentionLease.reset();
    if (m_firstCandidateVideoOutput->lease.RetireComplete() !=
        VulkanOutputTargetPoolStatus::RETIRED)
      return VulkanRuntimePqPresentationGraphStatus::WAITING_FOR_ACQUIRE;
    m_firstCandidateVideoOutput.reset();
  }
  m_firstCandidateVideoWorkTicket.reset();
  m_firstCandidateVideoOutputIdentity.reset();
  m_firstCandidateVideoRetentionLeaseIdentity.reset();
  m_firstCandidateVideoOutputPromoted = false;
  m_firstCandidateVideoCancellationStarted = false;
  return VulkanRuntimePqPresentationGraphStatus::CANCELLED;
}

void VulkanRuntimePqPresentationGraph::ProgressAcceptedAcquireCancellation() noexcept
{
  if ((m_pendingAcquireCancelling && !m_pendingCopyBusy) ||
      (m_executor && m_executor->State() == VulkanWaylandPresentationStatus::ACQUIRE_CANCEL_PENDING))
    static_cast<void>(CancelPendingAcquire());
}

bool VulkanRuntimePqPresentationGraph::IsPending() const noexcept
{
  return m_pendingCopy.has_value() || m_pendingAcquirePermit.has_value() ||
         (m_directExecutor && m_directExecutor->IsPending()) ||
         (m_executor && m_executor->IsPending());
}
} // namespace KODI::RENDERING::VULKAN
