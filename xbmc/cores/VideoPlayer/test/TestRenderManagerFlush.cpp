/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include <array>
#include <algorithm>
#include <string>
#include <type_traits>
#include <vector>
#include "ServiceBroker.h"
#include "application/AppInboundProtocol.h"
#include "application/Application.h"
#include "application/ApplicationPresentationPolicy.h"
#include "cores/IPlayerCallback.h"
#include "cores/VideoPlayer/VideoRenderers/HwDecRender/DRMPRIMEFlush.h"
#include "cores/VideoPlayer/VideoPlayer.h"
#include "cores/VideoPlayer/VideoRenderers/RendererFallbackPolicy.h"
#include "cores/VideoPlayer/VideoRenderers/RenderManager.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlags.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboCompletion.h"
#include "cores/VideoPlayer/VideoFieldProcessingRequirement.h"
#include "rendering/vulkan/VulkanRuntimeGenerationController.h"
#include "rendering/vulkan/test/VulkanRuntimeGenerationControllerTestAccess.h"
#include "rendering/vulkan/test/VulkanNativeGraphTestFixture.h"
#include "messaging/ApplicationMessenger.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFlushTransaction.h"
#include "windowing/WinSystem.h"
#include "windowing/GraphicContext.h"
#include "windowing/wayland/WinSystemWayland.h"
#include "windowing/wayland/WinSystemWaylandVulkan.h"
#include "windowing/wayland/ColorManager.h"
#include "windowing/wayland/QualifiedOutputSurfaceTransition.h"
#include "windowing/wayland/test/WaylandVulkanOutputRealizationTestAccess.h"
#include "jobs/JobManager.h"
#include "settings/DisplaySettings.h"

#include <future>
#include <limits>
#include <thread>
#include <utility>

#include <gtest/gtest.h>
#include <condition_variable>
#include <mutex>

#include <random>
using namespace std::chrono_literals;

namespace
{
std::function<void()> g_a3bPostQueryCapabilityObserver;
std::function<void()> g_a3bPostQueryRendererDestructionObserver;
} // unnamed namespace

TEST(TestRenderManagerFlush, PendingCompletionClassificationAddsNoReleaseEvidence)
{
  RendererFlushResult result;
  result.backendError = KODI::VIDEO::LIBPLACEBO::IsRendererCompletionBackendFailure(
      KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileStatus::PENDING);

  EXPECT_FALSE(result.backendError);
  EXPECT_FALSE(result.gpuIdle);
  EXPECT_TRUE(result.slots.empty());
}

class CTestRenderMsg final : public IRenderMsg
{
protected:
  void VideoParamsChange() override {}
  void GetDebugInfo(std::string&, std::string&, std::string&) override {}
  void UpdateClockSync(bool) override {}
  void UpdateRenderInfo(CRenderInfo&) override {}
  void UpdateRenderBuffers(int, int, int) override {}
  void UpdateGuiRender(bool) override {}
  void UpdateVideoRender(bool) override {}
  CVideoSettings GetVideoSettings() const override { return {}; }
};

class CRecordingOutputCommandWinSystem final : public CWinSystemBase
{
public:
  CRenderSystemBase* GetRenderSystem() override { return renderSystem; }
  bool CreateNewWindow(const std::string&, bool, RESOLUTION_INFO&) override { return true; }
  bool ResizeWindow(int, int, int, int) override { return true; }
  bool SetFullScreen(bool, RESOLUTION_INFO&, bool) override { return true; }
  void Register(IDispResource*) override {}
  void Unregister(IDispResource*) override {}
  DisplayCapabilityQuery QueryDisplayCapabilities() const override { return displayQuery; }
  KODI::VIDEO::OutputSurfacePreparationProducerSnapshot
  GetOutputPreparationSurfaceSnapshot() const override
  {
    return outputPreparationSurfaceSnapshot;
  }
  KODI::VIDEO::GuiCompositePreparationProducerSnapshot
  GetOutputPreparationGuiSnapshot() const override
  {
    return outputPreparationGuiSnapshot;
  }
  bool UsesPlatformPresentationActivation() const noexcept override
  {
    return platformPresentationActivation;
  }
  HDR_STATUS GetOSHDRStatus() override { return osHdrStatus; }
  KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  SubmitCurrentOutputAuthorizationCommandWithStatus(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) override
  {
    commands.push_back(command);
    if (onOutputCommandDispatch)
      onOutputCommandDispatch(command);
    if (deliveryStatusIndex < deliveryStatusSequence.size())
      return deliveryStatusSequence[deliveryStatusIndex++];
    return accept ? deliveryStatus
                  : KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::REJECTED;
  }
  std::optional<KODI::WINDOWING::PresentationGeometry> GetPresentationGeometry() const override
  {
    return presentationGeometry;
  }
  std::optional<KODI::WINDOWING::PresentationSurfaceIdentity>
  GetPresentationSurfaceIdentity() const override
  {
    return presentationSurfaceIdentity;
  }
  KODI::VIDEO::QualifiedOutputPresentationReadiness ObserveQualifiedOutputPresentationReadiness(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand&) const override
  {
    return qualifiedOutputReadiness;
  }
  bool OnVideoOutputPreparationRequested(
      const KODI::VIDEO::VideoOutputPreparationRequest& request) override
  {
    preparationRequests.push_back(request);
    if (callOrder)
      callOrder->emplace_back("PREPARE");
    return acceptVideoOutputPreparationRequests;
  }
  void OnRuntimeContentRequirementChanged(
      const KODI::WINDOWING::RuntimeContentRequirementPublication& publication) override
  {
    contentRequirementPublications.push_back(publication);
  }
  KODI::CSignalRegistration RegisterOnOutputAuthorityInvalidation(
      const OutputAuthorityInvalidationHandler& handler) override
  {
    return outputAuthorityInvalidationHandlers.Register(handler);
  }
  void SetSystemNeutralOutputCompletionLedger(
      std::shared_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger> ledger) override
  {
    CWinSystemBase::SetSystemNeutralOutputCompletionLedger(ledger);
    if (!ledger)
    {
      idleSdrCompletionHandler = {};
      return;
    }
    const std::weak_ptr<KODI::VIDEO::SystemNeutralOutputCompletionLedger> weakLedger = ledger;
    idleSdrCompletionHandler =
        [this, weakLedger](const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
                           bool physicalSuccess)
    {
      if (const auto locked = weakLedger.lock())
        completionResult = locked->Complete(command, physicalSuccess);
    };
  }
  void EmitOutputAuthorityInvalidation(OutputAuthorityInvalidation event)
  {
    outputAuthorityInvalidationHandlers.Invoke(
        CWinSystemBase::OutputAuthorityInvalidationEvent{event, 0});
  }

  DisplayCapabilityQuery displayQuery{};
  KODI::VIDEO::OutputSurfacePreparationProducerSnapshot outputPreparationSurfaceSnapshot;
  KODI::VIDEO::GuiCompositePreparationProducerSnapshot outputPreparationGuiSnapshot;
  HDR_STATUS osHdrStatus{HDR_STATUS::HDR_UNSUPPORTED};
  bool platformPresentationActivation{false};
  bool accept{true};
  CRenderSystemBase* renderSystem{nullptr};
  KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus deliveryStatus{
      KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED};
  std::vector<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
      deliveryStatusSequence;
  size_t deliveryStatusIndex{0};
  std::vector<KODI::VIDEO::CurrentOutputAuthorizationCommand> commands;
  std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&)>
      onOutputCommandDispatch;
  std::vector<KODI::VIDEO::VideoOutputPreparationRequest> preparationRequests;
  bool acceptVideoOutputPreparationRequests{true};
  std::vector<KODI::WINDOWING::RuntimeContentRequirementPublication>
      contentRequirementPublications;
  std::vector<std::string>* callOrder{};
  std::optional<KODI::WINDOWING::PresentationGeometry> presentationGeometry;
  std::optional<KODI::WINDOWING::PresentationSurfaceIdentity> presentationSurfaceIdentity;
  std::function<void(const KODI::VIDEO::CurrentOutputAuthorizationCommand&, bool)>
      idleSdrCompletionHandler;
  std::optional<KODI::VIDEO::SystemNeutralOutputCompletionLedgerResult> completionResult;
  KODI::VIDEO::QualifiedOutputPresentationReadiness qualifiedOutputReadiness{
      KODI::VIDEO::QualifiedOutputPresentationReadiness::UNKNOWN};

private:
  KODI::CSignalHandlerList<OutputAuthorityInvalidationHandler> outputAuthorityInvalidationHandlers;
};

// Run the production Wayland output-invalidation queue and message consumer
// without requiring an EGL context or a compositor connection. Only the
// physical command submission is simulated; queueing, registration and
// signal delivery remain the real CWinSystemWayland implementation.
class CQueuedIdleSdrWaylandWinSystem final : public KODI::WINDOWING::WAYLAND::CWinSystemWayland
{
public:
  KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus
  SubmitCurrentOutputAuthorizationCommandWithStatus(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) override
  {
    ++dispatchDepth;
    maximumDispatchDepth = std::max(maximumDispatchDepth, dispatchDepth);
    commands.push_back(command);
    if (!origin &&
        command.authorization.owner == KODI::VIDEO::OutputAuthorizationOwner::SYSTEM_NEUTRAL)
    {
      origin = command;
      queuedReplacement = true;
      const auto begin = replacementSurface.BeginPhysicalLifetime(
          KODI::VIDEO::OutputSurfaceEncoding::SDR);
      EXPECT_EQ(begin.status,
                KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
      const auto publish = replacementSurface.PublishAvailable(
          KODI::VIDEO::OutputSurfaceEncoding::SDR, 10,
          KODI::VIDEO::OutputColorRange::FULL);
      EXPECT_EQ(publish.status,
                KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
      replacementLifetime = KODI::WINDOWING::WAYLAND::QualifiedOutputSurfaceLifetime{
          command, replacementSurface.GetSnapshot().publicationGeneration,
          KODI::VIDEO::OutputSurfaceEncoding::SDR,
          KODI::WINDOWING::WAYLAND::QualifiedOutputSurfaceSuccessorState::AWAITING_EXACT_SUCCESSOR};
      if (queueOriginInvalidation)
      {
        const uint64_t identity =
            QueueOutputAuthorityInvalidation(OutputAuthorityInvalidation::SURFACE_REPLACEMENT);
        queuedInvalidationIds.push_back(identity);
        queuedInvalidationIdsByCommand[{command.mailboxGeneration,
                                        command.qualificationGeneration}]
            .push_back(identity);
      }
      --dispatchDepth;
      originatingDispatchReturned = true;
      return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::PENDING;
    }

    if (!origin || !replacementLifetime ||
        KODI::WINDOWING::WAYLAND::ClassifyQualifiedOutputSurfaceAlreadyCurrent(
            command, replacementSurface.GetSnapshot(), *replacementLifetime,
            KODI::WINDOWING::WAYLAND::OutputPresentationAdmission::GUI_CONTROL) !=
            KODI::WINDOWING::WAYLAND::QualifiedOutputSurfaceAlreadyCurrentStatus::ACCEPTED)
    {
      --dispatchDepth;
      return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::STALE;
    }

    const auto admitted = transactionCoordinator.SubmitPendingOutputSuccessor(command);
    if (admitted != KODI::WINDOWING::WAYLAND::WaylandPendingOutputSuccessorStatus::ACCEPTED)
    {
      --dispatchDepth;
      return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::STALE;
    }
    acceptedSuccessors.push_back(command);
    --dispatchDepth;
    return KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED;
  }

  bool RetainCanonicalIdleSdrSuccessor(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) override
  {
    return recovery.Retain(command, command.qualificationGeneration);
  }

  std::vector<uint64_t> GetOutputAuthorityInvalidationIdsForCommand(
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command) const override
  {
    const auto key = std::pair{command.mailboxGeneration, command.qualificationGeneration};
    const auto it = queuedInvalidationIdsByCommand.find(key);
    return it == queuedInvalidationIdsByCommand.end() ? std::vector<uint64_t>{} : it->second;
  }

  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus>
  ServiceCanonicalIdleSdrSuccessor() override
  {
    ++serviceCalls;
    return KODI::WINDOWING::WAYLAND::ServiceWaylandIdleSdrRecoveryState(
        recovery,
        [this](const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
        {
          if (!origin || command.mailboxGeneration <= origin->mailboxGeneration ||
              command.qualificationGeneration <= origin->qualificationGeneration)
            return KODI::WINDOWING::WAYLAND::WaylandPendingOutputSuccessorStatus::STALE;
          return transactionCoordinator.ValidatePendingOutputSuccessor(command);
        },
        [this](const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
        {
          EXPECT_TRUE(originatingDispatchReturned);
          EXPECT_EQ(dispatchDepth, 0U);
          return DeliverCurrentOutputAuthorizationCommandWithStatus(command);
        });
  }

  DisplayCapabilityQuery QueryDisplayCapabilities() const override { return {}; }
  std::vector<KODI::VIDEO::CurrentOutputAuthorizationCommand> commands;
  std::vector<KODI::VIDEO::CurrentOutputAuthorizationCommand> acceptedSuccessors;
  std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> origin;
  KODI::VIDEO::OutputSurfacePreparationProducerOwner replacementSurface;
  std::optional<KODI::WINDOWING::WAYLAND::QualifiedOutputSurfaceLifetime> replacementLifetime;
  KODI::WINDOWING::WAYLAND::CWaylandActiveOutputTransactionCoordinator transactionCoordinator;
  KODI::WINDOWING::WAYLAND::CWaylandIdleSdrRecoveryState recovery;
  unsigned int serviceCalls{0};
  unsigned int dispatchDepth{0};
  unsigned int maximumDispatchDepth{0};
  bool originatingDispatchReturned{false};
  bool queuedReplacement{false};
  bool queueOriginInvalidation{true};
  std::vector<uint64_t> queuedInvalidationIds;
  std::map<std::pair<uint64_t, uint64_t>, std::vector<uint64_t>> queuedInvalidationIdsByCommand;

  uint64_t QueueReplacementForTest()
  {
    const auto currentOrigin = recovery.Peek();
    const auto lifetimeOrigin = currentOrigin ? currentOrigin->command : origin;
    if (lifetimeOrigin)
    {
      const auto begin = replacementSurface.BeginPhysicalLifetime(
          KODI::VIDEO::OutputSurfaceEncoding::SDR);
      EXPECT_EQ(begin.status,
                KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
      const auto publish = replacementSurface.PublishAvailable(
          KODI::VIDEO::OutputSurfaceEncoding::SDR, 10,
          KODI::VIDEO::OutputColorRange::FULL);
      EXPECT_EQ(publish.status,
                KODI::VIDEO::OutputPreparationProducerPublicationStatus::PUBLISHED);
      replacementLifetime = KODI::WINDOWING::WAYLAND::QualifiedOutputSurfaceLifetime{
          *lifetimeOrigin, replacementSurface.GetSnapshot().publicationGeneration,
          KODI::VIDEO::OutputSurfaceEncoding::SDR,
          KODI::WINDOWING::WAYLAND::QualifiedOutputSurfaceSuccessorState::
              AWAITING_EXACT_SUCCESSOR};
    }
    return QueueOutputAuthorityInvalidation(OutputAuthorityInvalidation::SURFACE_REPLACEMENT);
  }

  void DrainQueuedInvalidationsForTest()
  {
    ProcessRuntimeWaylandState();
  }

protected:
  void SetContextSize(CSizeInt) override {}
};

class CTestPlayerCallback final : public IPlayerCallback
{
public:
  void OnPlayBackEnded() override {}
  void OnPlayBackStarted(const CFileItem&) override {}
  void OnPlayBackStopped() override {}
  void OnPlayBackError() override {}
  void OnQueueNextItem() override {}
};

class CTestVideoPlayerForIdleCompletion final : public CVideoPlayer
{
public:
  using CVideoPlayer::CVideoPlayer;
  CRenderManager& RenderManagerForTest() { return m_renderManager; }
  void MarkCloseFinalizedForTest() { m_closeFinalized = true; }
};

class CVideoPlayerAuthorityRouterProbe final : public CVideoPlayer
{
public:
  static void Dispatch(CRenderManager& renderManager,
                       const CWinSystemBase::OutputAuthorityInvalidationEvent& event)
  {
    DispatchOutputAuthorityInvalidation(renderManager, event);
  }
};

class CScopedWinSystemRegistration final
{
public:
  explicit CScopedWinSystemRegistration(CWinSystemBase* replacement)
      : m_previous(CServiceBroker::GetWinSystem())
  {
    CServiceBroker::RegisterWinSystem(replacement);
  }
  ~CScopedWinSystemRegistration() { CServiceBroker::RegisterWinSystem(m_previous); }

private:
  CWinSystemBase* m_previous;
};

class CScopedJobManagerRegistration final
{
public:
  CScopedJobManagerRegistration()
  {
    if (!CServiceBroker::GetJobManager())
    {
      CServiceBroker::RegisterJobManager(std::make_shared<CJobManager>());
      m_registered = true;
    }
  }
  ~CScopedJobManagerRegistration()
  {
    if (m_registered)
      CServiceBroker::UnregisterJobManager();
  }

private:
  bool m_registered{false};
};

class CScopedProcessThreadMessenger final
{
public:
  CScopedProcessThreadMessenger()
      : m_previous(CServiceBroker::GetAppMessenger()),
        m_messenger(std::make_shared<KODI::MESSAGING::CApplicationMessenger>())
  {
    m_messenger->SetProcessThread(std::this_thread::get_id());
    CServiceBroker::RegisterAppMessenger(m_messenger);
  }
  ~CScopedProcessThreadMessenger()
  {
    if (m_previous)
      CServiceBroker::RegisterAppMessenger(m_previous);
    else
      CServiceBroker::UnregisterAppMessenger();
  }

private:
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_previous;
  std::shared_ptr<KODI::MESSAGING::CApplicationMessenger> m_messenger;
};

class CTestSubmissionRenderer final : public CBaseRenderer
{
public:
  struct RetirementNotification
  {
    RenderFrameHandle handle;
    RendererRetirementReason reason{RendererRetirementReason::NONE};
  };

  CTestSubmissionRenderer(
      RendererSubmissionStatus status,
      RendererSubmissionCapacity capacity,
      RendererSubmissionDisposition disposition =
          RendererSubmissionDisposition::CALLER_RETAINED)
    : m_status(status),
      m_capacity(capacity),
      m_disposition(disposition)
  {
  }

  ~CTestSubmissionRenderer() override
  {
    if (destructionObserver)
      destructionObserver();
  }

  bool Configure(const VideoPicture&, float, unsigned int) override
  {
    ++configureCalls;
    if (configuredRenderMethod)
      ReportRenderMethodChanged(*configuredRenderMethod);
    return true;
  }
  bool IsConfigured() override { return true; }
  void AddVideoPicture(const VideoPicture&, int) override {}
  RendererSubmissionResult SubmitVideoPicture(const VideoPicture&,
                                              const RenderFrameHandle& handle) override
  {
    ++submissionCalls;
    if (submissionObserver)
      submissionObserver(handle);
    {
      std::unique_lock lock(operationMutex);
      submissionEntered = true;
      operationCondition.notify_all();
      operationCondition.wait(lock, [this] { return !blockSubmission || allowSubmissionReturn; });
    }
    return {m_status, m_disposition};
  }
  void SetCurrentSourceLifetimeAuthority(
      const VideoSourceLifetimeIdentity& lifetime) noexcept override
  {
    sourceLifetimeAuthorities.push_back(lifetime);
  }
  RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) override
  {
    ++qualifiedSubmissionCalls;
    submittedColorRequest = colorRequest;
    return SubmitVideoPicture(picture, handle);
  }
  KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::QualifiedVideoExecution& execution) const override
  {
    if (forcedAdmissionRejection)
      return KODI::VIDEO::RejectQualifiedVideoExecution(execution,
                                                       *forcedAdmissionRejection);
    if (forcedOutputBinding)
    {
      const auto* const identity = execution.Identity();
      const auto* const handle = execution.Handle();
      const auto* const direct = execution.DirectAuthorization();
      const auto* const process = execution.ProcessRequest();
      const uint64_t rendererGeneration =
          direct ? direct->rendererGeneration : process ? process->rendererGeneration : 0;
      if (identity && handle && rendererGeneration != 0 &&
          execution.RendererExecutionGeneration() != 0 && forcedOutputBinding->IsValid())
      {
        return {KODI::VIDEO::RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
                KODI::VIDEO::RendererQualifiedExecutionRejection::NONE,
                *identity,
                *handle,
                rendererGeneration,
                execution.RendererExecutionGeneration(),
                forcedOutputBinding};
      }
    }
    auto admission = CBaseRenderer::AdmitQualifiedExecution(execution);
    return admission;
  }
  KODI::VIDEO::RendererQualifiedExecutionCapability GetQualifiedExecutionCapability() const override
  {
    return {qualifiedExecutionRendererGeneration, qualifiedExecutionExact,
            qualifiedExecutionFallback};
  }
  KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const override
  {
    return (qualifiedExecutionExact || qualifiedExecutionFallback)
               ? KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR
               : KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY;
  }
  RendererSubmissionCapacity GetSubmissionCapacity() const override { return m_capacity; }
  void SetSubmissionOutcome(RendererSubmissionStatus status,
                            RendererSubmissionCapacity capacity)
  {
    m_status = status;
    m_capacity = capacity;
  }
  uint64_t ExecutionGeneration() const { return GetRendererExecutionGeneration(); }
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output) override
  {
    if (callOrder)
      callOrder->emplace_back("ACK");
    submittedColorOutput = output;
    return colorOutputStatus;
  }
  KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output,
      const KODI::VIDEO::OutputImageDescriptionContract* imageDescription) override
  {
    submittedOutputImageDescription = imageDescription
                                          ? std::optional{*imageDescription}
                                          : std::nullopt;
    return SubmitColorOutputSignal(output);
  }
  KODI::VIDEO::PresentationTargetRealizationParticipantObservation
  GetPresentationTargetRealizationObservation() const override
  {
    return presentationTargetParticipantObservation;
  }
  void BindPresentationTargetRealization(
      const KODI::VIDEO::PresentationTargetRealizationBinding& binding) override
  {
    ++presentationTargetBindingCalls;
    presentationTargetBinding = binding;
    KODI::VIDEO::PresentationTargetRealizationObservation observation;
    observation.binding = binding;
    observation.lifecycle = KODI::VIDEO::PresentationTargetRealizationLifecycle::READY;
    observation.current = true;
    presentationTargetParticipantObservation.realization = std::move(observation);
  }
  std::optional<KODI::VIDEO::PresentationTargetRealizationBinding>
  GetPresentationTargetRealizationBinding() const override
  {
    return presentationTargetBinding;
  }
  KODI::VIDEO::DisplacedPresentationTargetRealizationRetirementResult
  RetirePresentationTargetRealizationForReplacement(
      const KODI::VIDEO::PresentationTargetGeneration& targetGeneration,
      const KODI::VIDEO::PresentationTargetIdentity& targetIdentity) override
  {
    ++presentationTargetReplacementRetirementCalls;
    replacementRetirementTargetGeneration = targetGeneration;
    replacementRetirementTargetIdentity = targetIdentity;
    if (presentationTargetReplacementRetirementObserver)
      presentationTargetReplacementRetirementObserver();
    return presentationTargetReplacementRetirementResult;
  }

  RendererRetirementNotificationStatus retirementNotificationStatus{
      RendererRetirementNotificationStatus::ACCEPTED};

  RendererTerminalPhysicalOwnershipTransferStatus terminalTransferStatus{
      RendererTerminalPhysicalOwnershipTransferStatus::UNSUPPORTED};
  size_t terminalTransferCalls{0};

  RendererTerminalPhysicalOwnershipTransferStatus TransferTerminalPhysicalOwnership() override
  {
    ++terminalTransferCalls;
    return terminalTransferStatus;
  }

  RendererRetirementNotificationStatus RetireFrame(
      const RenderFrameHandle& handle,
      RendererRetirementReason reason) override
  {
    std::unique_lock lock(operationMutex);
    retirementNotifications.push_back({handle, reason});
    retirementEntered = true;
    operationCondition.notify_all();
    operationCondition.wait(
        lock, [this] { return !blockRetirement || allowRetirementReturn; });
    return retirementNotificationStatus;
  }

  RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle) override
  {
    releasedHandles.push_back(handle);
    {
      std::unique_lock lock(operationMutex);
      releaseEntered = true;
      operationCondition.notify_all();
      operationCondition.wait(lock, [this] { return !blockRelease || allowReleaseReturn; });
    }
    if (releaseStatuses.empty())
      return RendererReleaseStatus::RELEASED;
    const auto status = releaseStatuses.front();
    releaseStatuses.pop_front();
    return status;
  }

  bool WaitForSubmissionEntry(std::chrono::milliseconds timeout)
  {
    std::unique_lock lock(operationMutex);
    return operationCondition.wait_for(lock, timeout, [this] { return submissionEntered; });
  }

  bool WaitForReleaseEntry(std::chrono::milliseconds timeout)
  {
    std::unique_lock lock(operationMutex);
    return operationCondition.wait_for(lock, timeout, [this] { return releaseEntered; });
  }

  bool WaitForRetirementEntry(std::chrono::milliseconds timeout)
  {
    std::unique_lock lock(operationMutex);
    return operationCondition.wait_for(
        lock, timeout, [this] { return retirementEntered; });
  }

  void AllowSubmissionReturn()
  {
    std::lock_guard lock(operationMutex);
    allowSubmissionReturn = true;
    operationCondition.notify_all();
  }

  void AllowReleaseReturn()
  {
    std::lock_guard lock(operationMutex);
    allowReleaseReturn = true;
    operationCondition.notify_all();
  }

  void AllowRetirementReturn()
  {
    std::lock_guard lock(operationMutex);
    allowRetirementReturn = true;
    operationCondition.notify_all();
  }
  KODI::VIDEO::RendererColorCapabilities GetColorCapabilities() const override
  {
    if (colorCapabilitiesObserver)
      colorCapabilitiesObserver();
    return colorCapabilities;
  }
  RendererFlushResult FlushWithDisposition(const RenderFlushRequest&) override
  {
    ++flushCalls;
    return {};
  }
  void UnInit() override {}
  void Update() override {}
  void RenderUpdate(int, int, bool, unsigned int, unsigned int) override
  {
    ++renderUpdateCalls;
    if (renderUpdateObserver)
      renderUpdateObserver();
  }
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  GetOutputPreparationRenderTargetSnapshot() const override
  {
    ++outputPreparationTargetSnapshotReads;
    if (outputPreparationTargetSnapshotObserver)
      outputPreparationTargetSnapshotObserver();
    return outputPreparationTargetSnapshot;
  }
  void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle) override
  {
    ++qualifiedOutputTargetPreparationCalls;
    preparedQualifiedOutputTargetHandle = handle;
    if (qualifiedOutputTargetPreparationObserver)
      qualifiedOutputTargetPreparationObserver(handle);
  }
  bool RenderCapture(int, CRenderCapture*) override { return false; }
  bool ConfigChanged(const VideoPicture&) override
  {
    ++configChangedCalls;
    return false;
  }
  bool SupportsMultiPassRendering() override { return false; }
  bool Supports(ESCALINGMETHOD) const override { return false; }

  void SetPresentationGeometry(const CRect& source, const CRect& destination, const CRect& view,
                               unsigned int orientation)
  {
    m_sourceRect = source;
    m_destRect = destination;
    m_viewRect = view;
    m_renderOrientation = orientation;
  }

  void SetRenderFlagsForTest(unsigned int flags) { m_iFlags = flags; }
  unsigned int RenderFlagsForTest() const { return m_iFlags; }

  std::mutex operationMutex;
  std::condition_variable operationCondition;
  bool blockSubmission{false};
  bool submissionEntered{false};
  bool allowSubmissionReturn{false};
  bool blockRelease{false};
  bool releaseEntered{false};
  bool allowReleaseReturn{false};
  bool blockRetirement{false};
  bool retirementEntered{false};
  bool allowRetirementReturn{false};

  int configureCalls{0};
  int configChangedCalls{0};
  int flushCalls{0};
  int submissionCalls{0};
  int qualifiedSubmissionCalls{0};
  std::vector<VideoSourceLifetimeIdentity> sourceLifetimeAuthorities;
  int renderUpdateCalls{0};
  int qualifiedOutputTargetPreparationCalls{0};
  mutable int outputPreparationTargetSnapshotReads{0};
  std::function<void()> renderUpdateObserver;
  std::function<void(const RenderFrameHandle&)> qualifiedOutputTargetPreparationObserver;
  mutable std::function<void()> outputPreparationTargetSnapshotObserver;
  RenderFrameHandle preparedQualifiedOutputTargetHandle;
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
      outputPreparationTargetSnapshot;
  std::optional<KODI::VIDEO::VideoColorRenderRequest> submittedColorRequest;
  std::optional<KODI::VIDEO::RendererQualifiedExecutionRejection> forcedAdmissionRejection;
  std::optional<KODI::VIDEO::RendererOutputExecutionBinding> forcedOutputBinding;
  std::function<void(const RenderFrameHandle&)> submissionObserver;
  std::optional<KODI::VIDEO::VideoOutputColorState> submittedColorOutput;
  std::optional<KODI::VIDEO::OutputImageDescriptionContract> submittedOutputImageDescription;
  KODI::VIDEO::ColorOutputSignalSubmissionStatus colorOutputStatus{
      KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED};
  KODI::VIDEO::PresentationTargetRealizationParticipantObservation
      presentationTargetParticipantObservation;
  std::optional<KODI::VIDEO::PresentationTargetRealizationBinding>
      presentationTargetBinding;
  size_t presentationTargetBindingCalls{0};
  KODI::VIDEO::DisplacedPresentationTargetRealizationRetirementResult
      presentationTargetReplacementRetirementResult;
  size_t presentationTargetReplacementRetirementCalls{};
  KODI::VIDEO::PresentationTargetGeneration replacementRetirementTargetGeneration;
  KODI::VIDEO::PresentationTargetIdentity replacementRetirementTargetIdentity;
  std::function<void()> presentationTargetReplacementRetirementObserver;
  uint64_t qualifiedExecutionRendererGeneration{1};
  bool qualifiedExecutionExact{true};
  bool qualifiedExecutionFallback{true};
  KODI::VIDEO::RendererColorCapabilities colorCapabilities;
  std::optional<int> configuredRenderMethod;
  std::function<void()> colorCapabilitiesObserver;
  std::function<void()> destructionObserver;
  std::deque<RendererReleaseStatus> releaseStatuses;
  std::vector<RenderFrameHandle> releasedHandles;
  std::vector<RetirementNotification> retirementNotifications;
  std::vector<std::string>* callOrder{};

private:
  RendererSubmissionStatus m_status;
  RendererSubmissionCapacity m_capacity;
  const RendererSubmissionDisposition m_disposition;
};


namespace
{
CBaseRenderer* CreateA3bPostQueryRenderer(CVideoBuffer*)
{
  auto* renderer = new CTestSubmissionRenderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE);

  renderer->colorCapabilitiesObserver =
      g_a3bPostQueryCapabilityObserver;
  renderer->destructionObserver =
      g_a3bPostQueryRendererDestructionObserver;

  return renderer;
}

class CScopedA3bPostQueryRendererFactory
{
public:
  CScopedA3bPostQueryRendererFactory()
  {
    VIDEOPLAYER::CRendererFactory::ClearRenderer();

    VIDEOPLAYER::CRendererFactory::RegisterRenderer(
        "default", CreateA3bPostQueryRenderer);

    VIDEOPLAYER::CRendererFactory::RegisterRenderer(
        "standalone-libplacebo", CreateA3bPostQueryRenderer);
  }

  ~CScopedA3bPostQueryRendererFactory()
  {
    VIDEOPLAYER::CRendererFactory::ClearRenderer();
    g_a3bPostQueryCapabilityObserver = {};
    g_a3bPostQueryRendererDestructionObserver = {};
  }

  CScopedA3bPostQueryRendererFactory(
      const CScopedA3bPostQueryRendererFactory&) = delete;

  CScopedA3bPostQueryRendererFactory& operator=(
      const CScopedA3bPostQueryRendererFactory&) = delete;
};

size_t g_replacementFactoryCalls;
CTestSubmissionRenderer* g_replacementCandidate;
std::optional<int> g_configuredRendererMethod;

CBaseRenderer* CreateReplacementRenderer(CVideoBuffer*)
{
  ++g_replacementFactoryCalls;
  g_replacementCandidate = new CTestSubmissionRenderer(
      RendererSubmissionStatus::ACCEPTED, RendererSubmissionCapacity::AVAILABLE);
  g_replacementCandidate->configuredRenderMethod = g_configuredRendererMethod;
  return g_replacementCandidate;
}

class CScopedReplacementRendererFactory
{
public:
  CScopedReplacementRendererFactory()
  {
    g_replacementFactoryCalls = 0;
    g_replacementCandidate = nullptr;
    g_configuredRendererMethod.reset();
    VIDEOPLAYER::CRendererFactory::ClearRenderer();
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("default", CreateReplacementRenderer);
    VIDEOPLAYER::CRendererFactory::RegisterRenderer("standalone-libplacebo",
                                                    CreateReplacementRenderer);
  }

  ~CScopedReplacementRendererFactory()
  {
    VIDEOPLAYER::CRendererFactory::ClearRenderer();
    g_replacementCandidate = nullptr;
    g_configuredRendererMethod.reset();
  }
};
} // unnamed namespace

class CTestRenderManagerFlushAccess
{
public:
  struct SubmissionSnapshot
  {
    VideoPictureIdentity identity;
    RenderFrameHandle handle;
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> workTicket;
  };

  using Frame = CRenderManager::PresentationFrame;

  struct OutputRetirementObservation
  {
    KODI::VIDEO::PresentationTargetRetirementEvidenceState status{
        KODI::VIDEO::PresentationTargetRetirementEvidenceState::UNKNOWN};
    bool activeMatch{};
    bool activeTargetToken{};
    bool pendingMatch{};
    bool pendingTargetToken{};
    bool retiringMatch{};
    bool retiringTargetToken{};
    int retiringTargetState{-1};
  };

  static bool UsesAuthorities(const CRenderManager& manager,
                              const KODI::VIDEO::PresentationTargetAuthority& presentation,
                              const KODI::VIDEO::VideoColorPolicyAuthority& colorPolicy,
                              const KODI::VIDEO::VideoOutputPreparationAuthority& output)
  {
    return &manager.m_presentationTargetAuthority == &presentation &&
           &manager.m_colorPolicySnapshotOwner == &colorPolicy &&
           &manager.m_outputPreparationAuthority == &output;
  }

  static const KODI::VIDEO::VideoOutputCoordinator* OutputCoordinator(
      const CRenderManager& manager)
  {
    return &manager.m_outputShadowObserver.Coordinator();
  }

  static OutputRetirementObservation ObserveOutputRetirement(
      CRenderManager& manager,
      const KODI::VIDEO::PresentationTargetUseCorrelation& target)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    const auto& coordinator = manager.m_outputShadowObserver.Coordinator();
    OutputRetirementObservation observation;
    observation.status = coordinator.ObservePresentationTargetOutputRetirement(target);
    if (const auto& active = coordinator.GetActive())
    {
      observation.activeMatch = active->targetUse == target;
      observation.activeTargetToken = active->resources.target && active->resources.target->IsValid();
    }
    if (const auto& pending = coordinator.GetPending())
    {
      observation.pendingMatch = pending->authorization.targetUse == target;
      observation.pendingTargetToken = pending->preparedResources.target &&
                                       pending->preparedResources.target->IsValid();
    }
    for (const auto& retiring : coordinator.GetRetiring())
    {
      if (retiring.targetUse != target)
        continue;
      observation.retiringMatch = true;
      observation.retiringTargetToken = retiring.target.token && retiring.target.token->IsValid();
      observation.retiringTargetState = static_cast<int>(retiring.target.state);
    }
    return observation;
  }

  static KODI::VIDEO::VideoColorPolicySnapshots BuildColorPolicySnapshotCandidate(
      CRenderManager& manager)
  {
    return manager.BuildColorPolicySnapshotCandidate();
  }

  struct RevocationFacts
  {
    KODI::VIDEO::VideoAuthorityRevocationEvent event;
    KODI::VIDEO::VideoAuthorityRevocationScope scopes;
    bool drainOutputShadowMailbox{false};
    bool drainRendererRetirementNotifications{false};
    RendererRetirementReason retirementReason{RendererRetirementReason::NONE};
    size_t retirementCount{0};
    std::optional<KODI::VIDEO::VideoAuthorityTargetResult> policyInputResult;
    std::optional<KODI::VIDEO::VideoAuthorityTargetResult> outputShadowResult;
    std::optional<KODI::VIDEO::VideoAuthorityTargetResult>
        outputPreparationCollectorResult;
  };

  struct PolicyPublication
  {
    KODI::VIDEO::VideoColorPolicySnapshots snapshots;
    std::optional<RevocationFacts> revocation;
  };

  struct SchedulerApplication
  {
    int result;
    std::optional<RevocationFacts> revocation;
  };

  template<typename T, typename = void>
  struct HasGenerationMember : std::false_type
  {
  };

  template<typename T>
  struct HasGenerationMember<T, std::void_t<decltype(std::declval<T>().generation)>>
    : std::true_type
  {
  };

  static_assert(std::is_copy_constructible_v<CRenderManager::AuthorityRevocationSnapshot>);
  static_assert(!HasGenerationMember<CRenderManager::AuthorityRevocationSnapshot>::value);

  static KODI::VIDEO::VideoSourceColorState SourceState(
      KODI::VIDEO::VideoSourceClassification classification =
          KODI::VIDEO::VideoSourceClassification::UNKNOWN,
      KODI::VIDEO::VideoSourceLayoutKind layoutKind = KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN)
  {
    KODI::VIDEO::VideoSourceColorState state;
    state.classification = classification;
    state.layout.kind = layoutKind;
    state.layout.decodedWidth = 1920;
    state.layout.decodedHeight = 1080;
    state.layout.visibleWidth = 1920;
    state.layout.visibleHeight = 1080;
    state.layout.codedWidth = 1920;
    state.layout.codedHeight = 1080;
    return state;
  }

  static CRenderManager::PresentationFrame MakeFrame(
      int index,
      uint64_t generation,
      double pts = 0.0,
      EFIELDSYNC field = FS_NONE,
      int method = CRenderManager::PRESENT_METHOD_SINGLE,
      CRenderManager::PresentationRequestType request =
          CRenderManager::PresentationRequestType::NORMAL,
      const KODI::VIDEO::VideoSourceColorState& sourceColorState = SourceState(),
      const KODI::VIDEO::VideoColorPolicyResult& colorPolicy = {},
      RendererSubmissionDisposition submissionDisposition =
          RendererSubmissionDisposition::BACKEND_RETAINED)
  {
    VideoPictureIdentity identity{1, generation, 1};
    return CRenderManager::PresentationFrame::Create(
        identity, generation, {index, generation}, sourceColorState, {}, {}, {}, {}, "", pts, field,
        static_cast<CRenderManager::EPRESENTMETHOD>(method), request, colorPolicy,
        submissionDisposition);
  }

  static KODI::VIDEO::VideoPresentationWorkTicket AttachIssueTicket(
      CRenderManager& manager, CRenderManager::PresentationFrame& frame, uint64_t ticketValue)
  {
    using namespace KODI::VIDEO;
    // The exact work ticket snapshots these policy generations in production. Keep the
    // synthetic scheduler-selected frame's policy lineage consistent with that ticket.
    frame.colorPolicy.rendererGeneration = 1;
    frame.colorPolicy.displayGeneration = 1;
    frame.colorPolicy.settingsGeneration = 1;
    VideoPresentationWorkTicket ticket;
    ticket.identity = {manager.m_videoWorkTicketAuthorityGeneration, ticketValue};
    ticket.source = frame.identity;
    ticket.handle = frame.handle;
    ticket.timelineGeneration = manager.m_dvdClock.GetTimelineGeneration();
    ticket.schedulerLifecycleGeneration = manager.m_schedulerLifecycleGeneration;
    ticket.rendererLifecycleGeneration = 1;
    ticket.rendererExecutionGeneration = 1;
    ticket.runtimeOwnerIdentity = 1;
    ticket.runtimeGeneration = 1;
    ticket.executionContextGeneration = 1;
    ticket.presentationTargetGeneration = 1;
    const PresentationTargetOutputProjection projection{
        OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
        OutputColorRange::FULL, OutputEncoding::SDR_BT709};
    const auto target = BuildPresentationTargetIdentity(
        KODI::WINDOWING::PresentationSurfaceIdentity{1},
        KODI::WINDOWING::PresentationDrawableGeneration{1}, projection,
        {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
         PresentationTargetAlphaRequirement::UNKNOWN});
    if (!target)
      return {};
    ticket.presentationTargetIdentity = *target;
    ticket.outputPolicyAuthorityIdentity = 1;
    ticket.outputPolicyGeneration = 1;
    ticket.rendererPolicyGeneration = 1;
    ticket.displayPolicyGeneration = 1;
    ticket.settingsPolicyGeneration = 1;
    frame.workTicket = ticket;
    manager.m_nextVideoWorkTicketIdentity =
        std::max(manager.m_nextVideoWorkTicketIdentity, ticketValue);
    return ticket;
  }

  static KODI::VIDEO::VideoPresentationOutputIdentity ExactIssueOutput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      uint64_t publicationGeneration,
      uint64_t slot,
      std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOperation = std::nullopt)
  {
    return {ticket.identity, ticket.source, publicationGeneration, 1, slot,
            ticket.handle.generation, ticket.presentationTargetGeneration, 1,
            ticket.executionContextGeneration, ticket.runtimeOwnerIdentity,
            ticket.runtimeGeneration, std::move(fieldOperation)};
  }

  static CRenderManager::PresentationFrame MakeSingleFieldPolicyFrame(
      int index,
      uint64_t generation,
      const KODI::VIDEO::VideoColorPolicyResult& colorPolicy)
  {
    return MakeFrame(index, generation, 0.0, FS_NONE, CRenderManager::PRESENT_METHOD_SINGLE,
                     CRenderManager::PresentationRequestType::NORMAL, SourceState(), colorPolicy,
                     RendererSubmissionDisposition::BACKEND_RETAINED);
  }

  static CRenderManager::PresentationFrame MakeTransportFrame(const VideoPicture& picture)
  {
    return CRenderManager::PresentationFrame::Create(
        picture.identity, picture.sourcePacketSequence, {4, 12}, picture.sourceColorState,
        picture.sourceScanState, picture.executionScanState, picture.sourceTemporalState,
        picture.sourceDisplayGeometry, picture.stereoMode, picture.pts, FS_NONE,
        CRenderManager::PRESENT_METHOD_SINGLE, CRenderManager::PresentationRequestType::NORMAL,
        {}, RendererSubmissionDisposition::BACKEND_RETAINED, {}, picture.sourceCodedFormat);
  }

  static KODI::VIDEO::VideoColorPolicyResult OutputPolicy(
      KODI::VIDEO::OutputEncoding encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020)
  {
    KODI::VIDEO::VideoColorPolicyResult policy;
    policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
    policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
    policy.reason = KODI::VIDEO::PolicyReason::NONE;
    policy.processing.path = KODI::VIDEO::ProcessingPath::DIRECT;
    policy.desiredOutput.encoding = encoding;
    policy.desiredOutput.mode = encoding == KODI::VIDEO::OutputEncoding::SDR_BT709
                                    ? KODI::VIDEO::VideoOutputMode::SDR
                                    : KODI::VIDEO::VideoOutputMode::HDR_PQ;
    if (encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020)
    {
      policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
      policy.desiredOutput.renderTarget.luminanceSource =
          KODI::VIDEO::HdrOutputLuminanceSource::ACTIVE_DISPLAY;
    }
    policy.rendererGeneration = 1;
    policy.displayGeneration = 1;
    policy.settingsGeneration = 1;
    return policy;
  }

  static KODI::VIDEO::VideoColorPolicyResult QualifiedOutputPolicy(
      KODI::VIDEO::OutputEncoding encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020)
  {
    auto policy = OutputPolicy(encoding);
    policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
    policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
    return policy;
  }

  static KODI::VIDEO::VideoColorPolicyResult StaticHdrDirectFallbackPolicy(
      KODI::VIDEO::VideoColorPolicyResult policy)
  {
    policy.disposition = KODI::VIDEO::PolicyDisposition::SAFE_FALLBACK;
    policy.execution = KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK;
    policy.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::DIRECT_PRESENTATION;
    policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
    policy.processing.dynamicMetadata = KODI::VIDEO::DynamicMetadataMode::RETAIN_ONLY;
    policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
    policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
    policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
    policy.desiredOutput.renderTarget.luminanceSource =
        KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
    return policy;
  }

  static KODI::VIDEO::VideoOutputAdapterPreparation OutputPreparation(
      KODI::VIDEO::OutputEncoding encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020)
  {
    using namespace KODI::VIDEO;
    const bool sdr = encoding == OutputEncoding::SDR_BT709;
    VideoOutputAdapterPreparation preparation;
    preparation.surface = {4, sdr ? OutputSurfaceEncoding::SDR : OutputSurfaceEncoding::PQ,
                           static_cast<uint8_t>(sdr ? 8 : 10), OutputColorRange::FULL,
                           OutputPreparationSupport::UNSUPPORTED};
    preparation.metadata = {5,
                            sdr ? OutputSurfaceEncoding::SDR : OutputSurfaceEncoding::PQ,
                            sdr ? OutputColorPrimaries::BT709 : OutputColorPrimaries::BT2020,
                            sdr ? OutputColorTransfer::SDR : OutputColorTransfer::PQ,
                            OutputColorRange::FULL,
                            OutputPreparationSupport::SUPPORTED,
                            OutputPreparationSupport::UNSUPPORTED,
                            15};
    preparation.target = {6,
                          7,
                          encoding,
                          OutputColorRange::FULL,
                          1920,
                          1080,
                          VideoRenderTargetFormat::RGBA16_FLOAT,
                          OutputPreparationSupport::UNSUPPORTED};
    preparation.gui = {8, sdr ? GuiCompositeEncoding::SDR_DIRECT : GuiCompositeEncoding::SDR_IN_PQ,
                       203.0F, OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED};
    return preparation;
  }

  static void SetOutputPreparation(CRenderManager& manager,
                                   KODI::VIDEO::VideoOutputAdapterPreparation preparation)
  {
    if (!manager.m_colorPolicySnapshotOwner.GetPublished())
      static_cast<void>(manager.m_colorPolicySnapshotOwner.Publish({}));
    std::optional<CRenderManager::AuthorityRevocationSnapshot> revocation;
    {
      std::unique_lock lock(manager.m_presentlock);
      revocation =
          manager.PublishOutputAdapterPreparationLocked(preparation);
    }
    if (revocation)
      manager.ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
  }

  static void SetOutputAdapterPreparationSnapshotForTest(
      CRenderManager& manager,
      KODI::VIDEO::VideoOutputAdapterPreparation preparation)
  {
    // This integrated replacement test models a new candidate using a separately qualified
    // immutable adapter snapshot. Publishing a live adapter change would intentionally revoke
    // the current authorization, which is a different transition from candidate replacement.
    std::unique_lock lock(manager.m_presentlock);
    manager.m_outputAdapterPreparation = std::move(preparation);
  }

  static void ClearOutputAdapterPreparationSnapshotForTest(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    manager.m_outputAdapterPreparation.reset();
  }

  static std::optional<KODI::VIDEO::VideoOutputAdapterPreparation> AcceptedOutputPreparation(
      const CRenderManager& manager)
  {
    return manager.m_outputAdapterPreparation;
  }

  static size_t StoredOutputPreparationComponents(const CRenderManager& manager)
  {
    return manager.m_outputPreparationAuthority.StoredComponentCount();
  }

  static std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand>
  LastOutputImageDescriptionPreparationCommand(const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.m_lastOutputImageDescriptionPreparationCommand;
  }

  static void SetOutputPreparationSemanticGenerations(CRenderManager& manager,
                                                      uint64_t surface,
                                                      uint64_t metadata,
                                                      uint64_t target,
                                                      uint64_t gui)
  {
    manager.m_outputPreparationAuthority.Collector().SetSemanticGenerationsForTest(
        surface, metadata, target, gui);
  }

  static std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> OutputAuthorization(
      CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame,
      uint64_t timelineGeneration)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.BuildCurrentOutputAuthorizationCommandLocked(frame, timelineGeneration);
  }

  static std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> IdleSdrAuthorization(
      CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.BuildCanonicalIdleSdrSuccessorCommandLocked();
  }

  static bool PublishOutputCommand(CRenderManager& manager,
                                   const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.Publish(command) ==
           KODI::VIDEO::CurrentOutputMailboxResult::PUBLISHED;
  }

  static KODI::VIDEO::CurrentOutputMailboxResult PublishDeferredOutputCommand(
      CRenderManager& manager,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.Publish(command);
  }

  static bool BeginOutputActivationDeferral(CRenderManager& manager,
                                            KODI::VIDEO::OutputTransitionCorrelation correlation)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.BeginActivationDeferral(correlation);
  }

  static bool EndOutputActivationDeferral(CRenderManager& manager,
                                          KODI::VIDEO::OutputTransitionCorrelation correlation)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.EndActivationDeferral(correlation);
  }

  static std::optional<KODI::VIDEO::CurrentOutputMailboxEvent> OutputMailboxEvent(
      CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.Peek();
  }

  static KODI::VIDEO::CurrentOutputMailboxResult InitializeOutputShadowQualification(
      CRenderManager& manager)
  {
    KODI::VIDEO::CurrentOutputMailboxResult result;
    {
      std::unique_lock lock(manager.m_outputShadowMutex);
      result = manager.m_outputAuthorizationMailbox.Invalidate();
    }
    if (result == KODI::VIDEO::CurrentOutputMailboxResult::INVALIDATED)
      manager.DrainOutputShadowMailbox();
    return result;
  }

  static std::optional<KODI::VIDEO::VideoOutputShadowObservation>
  ObserveNextOutputShadowEvent(CRenderManager& manager, std::string& baselineInputs)
  {
    using namespace KODI::VIDEO;
    std::unique_lock lock(manager.m_outputShadowMutex);
    const auto event = manager.m_outputAuthorizationMailbox.Peek();
    if (!event)
      return std::nullopt;
    baselineInputs = BaselineAdoptionInputs(manager);
    const auto observation =
        manager.m_outputShadowObserver.Observe(*event, event->qualificationGeneration);
    if (observation.reason != VideoOutputShadowReason::GENERATION_EXHAUSTED)
      static_cast<void>(manager.m_outputAuthorizationMailbox.Consume(*event));
    return observation;
  }

  static KODI::VIDEO::CurrentOutputMailboxResult TransferIdleSdr(
      CRenderManager& manager,
      const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    const auto result = manager.m_outputAuthorizationMailbox.TransferSystemNeutralToPlatform(command);
    if (result == KODI::VIDEO::CurrentOutputMailboxResult::TRANSFERRED_TO_PLATFORM)
      manager.m_transferredCanonicalIdleSdrSuccessor = command;
    return result;
  }

  static const std::optional<KODI::VIDEO::PendingOutputRecord>& ShadowPending(
      const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.Coordinator().GetPending();
  }

  static std::optional<KODI::VIDEO::OutputTransitionCorrelation> ShadowPendingCorrelation(
      const CRenderManager& manager)
  {
    const auto& coordinator = manager.m_outputShadowObserver.Coordinator();
    const auto& pending = coordinator.GetPending();
    return pending ? coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
  }

  static std::optional<KODI::VIDEO::ActiveOutputRecord> ShadowActiveOutput(
      const CRenderManager& manager)
  {
    const auto& active = manager.m_outputShadowObserver.Coordinator().GetActive();
    return active;
  }

  static std::optional<KODI::VIDEO::OutputTransitionCorrelation> ShadowCorrelation(
      const CRenderManager& manager, uint64_t transitionGeneration)
  {
    return manager.m_outputShadowObserver.Coordinator().Correlate(transitionGeneration);
  }

  static std::vector<KODI::VIDEO::RetiringOutputRecord> ShadowRetiringOutputs(
      const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.Coordinator().GetRetiring();
  }

  static bool ShadowHasActive(const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.Coordinator().GetActive().has_value();
  }

  static KODI::VIDEO::OutputCoordinatorResult AdoptSdrGuiBaseline(CRenderManager& manager)
  {
    using namespace KODI::VIDEO;
    OutputResourceTokens resources;
    resources.surface = OutputResourceToken{41};
    resources.metadata = OutputResourceRequirement::NotRequired();
    resources.target = OutputResourceRequirement::NotRequired();
    resources.runtimeOutputTarget = OutputResourceRequirement::Ready(OutputResourceToken{42});
    resources.gui = OutputResourceRequirement::NotRequired();
    const PresentationTargetOutputProjection projection{
        OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
        OutputColorRange::FULL, OutputEncoding::SDR_BT709};
    const auto identity = BuildPresentationTargetIdentity(
        KODI::WINDOWING::PresentationSurfaceIdentity{1},
        KODI::WINDOWING::PresentationDrawableGeneration{1}, projection,
        {PresentationTargetComponentModel::RGB,
         PresentationTargetPrecisionRequirement::UNKNOWN,
         PresentationTargetAlphaRequirement::UNKNOWN});
    if (!identity)
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
    const PresentationTargetUseCorrelation targetUse{{42}, *identity};
    VideoOutputContracts contracts;
    contracts.surface = {OutputSurfaceEncoding::SDR, 8, OutputColorRange::FULL};
    contracts.metadata.encoding = OutputSurfaceEncoding::SDR;
    contracts.target.encoding = OutputEncoding::SDR_BT709;
    contracts.target.primaries = OutputColorPrimaries::BT709;
    contracts.target.transfer = OutputColorTransfer::SDR;
    contracts.gui = {GuiCompositeEncoding::SDR_DIRECT, 203.0F, OutputColorRange::FULL};
    contracts.participants = OutputParticipantComposition::GUI_ONLY;
    contracts.videoRenderTargetRequired = false;
    contracts.outputWidth = 1920;
    contracts.outputHeight = 1080;
    contracts.executionContextGeneration = 1;
    return manager.m_outputShadowObserver.Coordinator().AdoptExistingOutputBaseline(
        targetUse, contracts, resources);
  }

  static std::optional<KODI::VIDEO::VideoPresentationWorkTicket> NativeSubmissionFrontier(
      const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.m_videoNativeSubmissionFrontier;
  }

  static int ShadowLastReason(const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.m_lastLoggedReason
               ? static_cast<int>(*manager.m_outputShadowObserver.m_lastLoggedReason)
               : -1;
  }

  static int ShadowLastClassification(const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.m_lastLoggedClassification
               ? static_cast<int>(*manager.m_outputShadowObserver.m_lastLoggedClassification)
               : -1;
  }

  static bool ShadowHasAuthorization(const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.Authorization().has_value();
  }

  static bool ShadowRequiresRequalification(const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.m_requiresRequalification;
  }

  static std::string ShadowMailboxState(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    const auto event = manager.m_outputAuthorizationMailbox.Peek();
    return fmt::format("count={} mailboxQualification={} observerQualification={} eventType={} ",
                       manager.m_outputAuthorizationMailbox.PendingCount(),
                       manager.m_outputAuthorizationMailbox.QualificationGeneration(),
                       manager.m_outputShadowObserver.m_qualificationGeneration,
                       event ? static_cast<int>(event->type) : -1);
  }

  static std::string BaselineAdoptionInputs(CRenderManager& manager)
  {
    const auto event = manager.m_outputAuthorizationMailbox.Peek();
    if (!event || !event->command || !event->command->preparation)
      return "event/command/preparation missing";
    const auto& baseline = manager.m_outputShadowObserver.m_existingPhysicalBaseline;
    const auto& preparation = *event->command->preparation;
    const auto built = BuildVideoOutputContracts(event->command->policy, preparation);
    const bool targetMatches = baseline && event->command->authorization.targetUse &&
                               *event->command->authorization.targetUse == baseline->targetUse;
    const bool surfaceMatches =
        baseline && built.IsValid() &&
        built.contracts.surface.encoding == baseline->surface.encoding &&
        built.contracts.surface.channelDepth == baseline->surface.channelDepth &&
        built.contracts.surface.range == baseline->surface.range;
    return fmt::format(
        "baselinePresent={} targetMatches={} surfaceMatches={} baselineTarget={}:{} "
        "commandTarget={}:{} "
        "baselineSurface={}/{}/{} commandSurface={}/{}/{}",
        baseline.has_value(), targetMatches, surfaceMatches,
        baseline ? baseline->targetUse.targetGeneration.value : 0,
        baseline ? baseline->targetUse.targetIdentity.drawable.value : 0,
        event->command->authorization.targetUse
            ? event->command->authorization.targetUse->targetGeneration.value
            : 0,
        event->command->authorization.targetUse
            ? event->command->authorization.targetUse->targetIdentity.drawable.value
            : 0,
        baseline ? static_cast<int>(baseline->surface.encoding) : -1,
        baseline ? baseline->surface.channelDepth : 0,
        baseline && baseline->surface.range ? static_cast<int>(*baseline->surface.range) : -1,
        static_cast<int>(built.contracts.surface.encoding), built.contracts.surface.channelDepth,
        static_cast<int>(built.contracts.surface.range));
  }

  static std::optional<KODI::VIDEO::OutputPresentationAuthorization> ShadowAuthorization(
      const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.Authorization();
  }

  static std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand> ShadowCurrentCommand(
      const CRenderManager& manager)
  {
    return manager.m_outputShadowObserver.CurrentCommand();
  }

  static std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  LatestOutputAuthorizationCommand(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.LatestCommand();
  }

  static size_t OutputAuthorizationPendingCount(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.PendingCount();
  }

  static uint64_t OutputShadowObserverQualification(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputShadowObserver.m_qualificationGeneration;
  }

  static uint64_t OutputShadowObserverGeneration(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputShadowObserver.m_observationGeneration;
  }

  static bool EndOutputTransitionServiceDeferral(
      CRenderManager& manager,
      KODI::VIDEO::OutputTransitionCorrelation correlation)
  {
    // This is the same persistent service operation used by Wayland after its activation
    // transaction settles. Unlike the RenderManager wrapper, it does not recursively drain
    // while the platform activation call is still on the stack.
    return manager.m_outputTransitionService.EndActivationDeferral(correlation);
  }

  static KODI::VIDEO::OutputCoordinatorResult BeginFinalShutdownRetirement(
      CRenderManager& manager,
      KODI::VIDEO::OutputOwnerInstanceIdentity runtimeOwner)
  {
    return manager.m_outputTransitionService.BeginFinalShutdownRetirement(runtimeOwner);
  }

  static bool PublishOutputAuthorization(CRenderManager& manager,
                                         const CRenderManager::PresentationFrame& frame,
                                         uint64_t timelineGeneration)
  {
    std::unique_lock lock(manager.m_presentlock);
    const auto command =
        manager.BuildCurrentOutputAuthorizationCommandLocked(frame, timelineGeneration);
    if (!command)
      return false;
    return manager.PublishOutputShadowCommandLocked(*command) ==
           KODI::VIDEO::CurrentOutputMailboxResult::PUBLISHED;
  }

  static bool SetCurrentAndPublishOutputAuthorization(
      CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame,
      uint64_t timelineGeneration)
  {
    std::unique_lock lock(manager.m_presentlock);
    SetCurrent(manager, frame);
    const auto command =
        manager.BuildCurrentOutputAuthorizationCommandLocked(frame, timelineGeneration);
    if (!command)
      return false;
    return manager.PublishOutputShadowCommandLocked(*command) ==
           KODI::VIDEO::CurrentOutputMailboxResult::PUBLISHED;
  }

  static void DrainOutputShadow(CRenderManager& manager) { manager.DrainOutputShadowMailbox(); }

  static void DrainOutputShadow(CRenderManager& manager,
                                const std::function<void()>& afterPreparation,
                                const std::function<void()>& beforeDiagnostic = {})
  {
    manager.DrainOutputShadowMailbox(afterPreparation, beforeDiagnostic);
  }

  using AuthorityExecution =
      CRenderManager::AuthorityRevocationExecutionResult;

  static std::optional<AuthorityExecution>
  CompleteAuthorityTransaction(
      CRenderManager& manager,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      bool admissionAlreadyClosed = false)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot>
        snapshot;

    {
      std::unique_lock lock(manager.m_presentlock);

      if (admissionAlreadyClosed)
      {
        manager.m_acceptingPresentations = false;
        manager.m_admissionClosurePendingRevocation = false;
      }

      snapshot =
          manager.BeginAuthorityRevocationLocked(request);
      if (!snapshot)
        return std::nullopt;

      const auto* rules =
          KODI::VIDEO::GetVideoAuthorityRevocationTargetRules(
              request.event);
      const bool policyMapped =
          rules &&
          std::any_of(
              rules->begin(), rules->end(),
              [](const auto& rule)
              {
                return rule.target ==
                       KODI::VIDEO::
                           VideoAuthorityRevocationTarget::
                               POLICY_INPUT_SNAPSHOT_AUTHORITY;
              });

      if (policyMapped)
      {
        const auto current =
            manager.m_colorPolicySnapshotOwner.GetPublished();
        manager.RevokePolicyInputSnapshotAuthorityLocked(
            *snapshot, request,
            current
                ? KODI::VIDEO::GetAuthorityTuple(*current)
                : KODI::VIDEO::
                      VideoColorPolicySnapshotAuthorityTuple{});
      }

      manager.FinalizeAuthorityRevocationLocked(*snapshot);
    }

    return manager.ExecuteAuthorityRevocationFanoutUnlocked(
        *snapshot);
  }

  static std::optional<AuthorityExecution>
  ExecuteUnfinalizedAuthorityTransaction(
      CRenderManager& manager,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot>
        snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      snapshot = manager.BeginAuthorityRevocationLocked(request);
    }

    if (!snapshot)
      return std::nullopt;

    return manager.ExecuteAuthorityRevocationFanoutUnlocked(
        *snapshot);
  }

  static std::optional<AuthorityExecution>
  PrepareRendererFlushExecution(
      CRenderManager& manager, RenderFlushReason reason)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot>
        snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      snapshot = manager.PrepareRendererFlushLocked({reason});
    }

    if (!snapshot)
      return std::nullopt;

    return manager.ExecuteAuthorityRevocationFanoutUnlocked(
        *snapshot);
  }

  static std::optional<AuthorityExecution>
  PublishOutputPreparationExecution(
      CRenderManager& manager,
      const KODI::VIDEO::VideoOutputAdapterPreparation&
          preparation)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot>
        snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      snapshot =
          manager.PublishOutputAdapterPreparationLocked(
              preparation);
    }

    if (!snapshot)
      return std::nullopt;

    return manager.ExecuteAuthorityRevocationFanoutUnlocked(
        *snapshot);
  }

  static void DiscardTimeline(CRenderManager& manager)
  {
    manager.DiscardBuffer(
        CRenderManager::RenderDiscardReason::
            TIMELINE_INVALIDATION);
  }

  static void DiscardForStarvation(CRenderManager& manager)
  {
    manager.DiscardBuffer(
        CRenderManager::RenderDiscardReason::
            BUFFER_STARVATION);
  }

  static void DiscardForPreserveFlush(CRenderManager& manager)
  {
    manager.DiscardBuffer(
        CRenderManager::RenderDiscardReason::PRESERVE_FLUSH);
  }

  static RevocationFacts Facts(
      const CRenderManager::AuthorityRevocationSnapshot& snapshot)
  {
    return {snapshot.event, snapshot.scopes, snapshot.drainOutputShadowMailbox,
            !snapshot.rendererRetirementNotifications.empty(), snapshot.retirementReason,
            snapshot.rendererRetirementNotifications.size(), snapshot.policyInputSnapshotResult,
            snapshot.outputShadowResult, snapshot.outputPreparationCollectorResult};
  }

  static std::optional<RevocationFacts> RevokeAuthority(
      CRenderManager& manager,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      snapshot = manager.BeginAuthorityRevocationLocked(request);
    }
    if (!snapshot)
      return std::nullopt;

    const RevocationFacts facts = Facts(*snapshot);
    manager.ExecuteAuthorityRevocationFanoutUnlocked(*snapshot);
    return facts;
  }

  static PolicyPublication PublishColorSnapshotsThroughManager(
      CRenderManager& manager,
      KODI::VIDEO::VideoColorPolicySnapshots candidate)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> snapshot;
    PolicyPublication result;
    {
      std::unique_lock lock(manager.m_presentlock);
      result.snapshots =
          manager.PublishColorPolicySnapshotsLocked(std::move(candidate), snapshot);
    }
    if (snapshot)
    {
      result.revocation = Facts(*snapshot);
      manager.ExecuteAuthorityRevocationFanoutUnlocked(*snapshot);
    }
    return result;
  }

  static std::optional<RevocationFacts> PublishOutputPreparationThroughManager(
      CRenderManager& manager,
      const KODI::VIDEO::VideoOutputAdapterPreparation& preparation)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      snapshot = manager.PublishOutputAdapterPreparationLocked(preparation);
    }
    if (!snapshot)
      return std::nullopt;

    const RevocationFacts facts = Facts(*snapshot);
    manager.ExecuteAuthorityRevocationFanoutUnlocked(*snapshot);
    return facts;
  }

  static std::optional<CRenderManager::AuthorityRevocationSnapshot> BeginAuthorityRevocation(
      CRenderManager& manager,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.BeginAuthorityRevocationLocked(request);
  }

  static AuthorityExecution ExecuteAuthorityRevocation(
      CRenderManager& manager, const CRenderManager::AuthorityRevocationSnapshot& snapshot)
  {
    return manager.ExecuteAuthorityRevocationFanoutUnlocked(snapshot);
  }

  static std::optional<RevocationFacts> PreparePresentationReset(CRenderManager& manager)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      snapshot = manager.PreparePresentationResetLocked();
    }
    if (!snapshot)
      return std::nullopt;
    const RevocationFacts facts = Facts(*snapshot);
    manager.ExecuteAuthorityRevocationFanoutUnlocked(*snapshot);
    return facts;
  }

  static std::optional<RevocationFacts> PrepareRendererFlush(
      CRenderManager& manager, RenderFlushReason reason)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      snapshot = manager.PrepareRendererFlushLocked({reason});
    }
    if (!snapshot)
      return std::nullopt;
    const RevocationFacts facts = Facts(*snapshot);
    manager.ExecuteAuthorityRevocationFanoutUnlocked(*snapshot);
    return facts;
  }

  struct RendererFlushMailboxObservation
  {
    std::optional<KODI::VIDEO::CurrentOutputMailboxEvent> event;
    std::optional<AuthorityExecution> execution;
  };

  static RendererFlushMailboxObservation PrepareRendererFlushAndCaptureMailboxEvent(
      CRenderManager& manager, RenderFlushReason reason)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      snapshot = manager.PrepareRendererFlushLocked({reason});
    }
    if (!snapshot)
      return {};

    // Capture the precise invalidation at the point where production has enqueued
    // it, before the ordinary owner fan-out drains that event.
    RendererFlushMailboxObservation observation;
    {
      std::unique_lock lock(manager.m_outputShadowMutex);
      observation.event = manager.m_outputAuthorizationMailbox.Peek();
    }
    observation.execution = manager.ExecuteAuthorityRevocationFanoutUnlocked(*snapshot);
    return observation;
  }

  static std::optional<RevocationFacts> ContainOwnership(CRenderManager& manager)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> snapshot;
    {
      std::unique_lock lock(manager.m_presentlock);
      CRenderManager::OwnershipValidationResult registry;
      registry.Record(CRenderManager::OwnershipValidationFailure::REGISTRY);
      snapshot =
          manager.ContainOwnershipCorruption("revocation transaction test", registry, {});
    }
    if (!snapshot)
      return std::nullopt;
    const RevocationFacts facts = Facts(*snapshot);
    manager.ExecuteAuthorityRevocationFanoutUnlocked(*snapshot);
    return facts;
  }

  static KODI::VIDEO::VideoAuthorityTargetResult InvalidateOutputShadow(
      CRenderManager& manager)
  {
    using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
    using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

    CRenderManager::AuthorityRevocationSnapshot snapshot;
    const KODI::VIDEO::VideoAuthorityRevocationRequest request{
        Event::TIMELINE_INVALIDATION,
        Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
            Scope::PLATFORM_PREPARATION};
    snapshot.event = request.event;
    snapshot.scopes = request.scopes;

    {
      std::unique_lock lock(manager.m_presentlock);
      manager.RevokeOutputShadowAuthorizationLocked(
          snapshot, request, std::nullopt);
    }

    return *snapshot.outputShadowResult;
  }

  static KODI::VIDEO::VideoAuthorityTargetResult RevokeOutputShadow(
      CRenderManager& manager,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      uint64_t expectedQualificationGeneration)
  {
    return manager.RevokeOutputShadowAuthorization(
        request, expectedQualificationGeneration);
  }

  static uint64_t OutputPreparationCollectorGeneration(
      const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.m_outputPreparationAuthority.QualificationGeneration();
  }

  static void SetOutputPreparationCollectorGeneration(
      CRenderManager& manager, uint64_t generation)
  {
    std::unique_lock lock(manager.m_presentlock);
    manager.m_outputPreparationAuthority.SetQualificationGenerationForTest(generation);
  }

  static KODI::VIDEO::VideoAuthorityTargetResult
  RevokeOutputPreparationCollector(
      CRenderManager& manager,
      const KODI::VIDEO::VideoAuthorityRevocationRequest& request,
      uint64_t expectedQualificationGeneration)
  {
    return manager.RevokeOutputPreparationCollector(
        request, expectedQualificationGeneration);
  }


  static size_t OutputShadowPendingCount(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.PendingCount();
  }

  static bool PresentationAndShadowLocksAreAvailable(CRenderManager& manager)
  {
    if (!manager.m_presentlock.try_lock())
      return false;
    manager.m_presentlock.unlock();
    if (!manager.m_outputShadowMutex.try_lock())
      return false;
    manager.m_outputShadowMutex.unlock();
    return true;
  }

  static bool StateLockHeldAndPresentationLockAvailable(CRenderManager& manager)
  {
    bool stateAvailable{false};
    bool presentationAvailable{false};
    std::thread observer(
        [&]
        {
          stateAvailable = manager.m_statelock.try_lock();
          if (stateAvailable)
            manager.m_statelock.unlock();
          presentationAvailable = manager.m_presentlock.try_lock();
          if (presentationAvailable)
            manager.m_presentlock.unlock();
        });
    observer.join();
    return !stateAvailable && presentationAvailable;
  }

  static bool StatePresentationAndShadowLocksAreAvailable(CRenderManager& manager)
  {
    if (!manager.m_statelock.try_lock())
      return false;
    manager.m_statelock.unlock();
    if (!manager.m_presentlock.try_lock())
      return false;
    manager.m_presentlock.unlock();
    if (!manager.m_outputShadowMutex.try_lock())
      return false;
    manager.m_outputShadowMutex.unlock();
    return true;
  }

  static void SetOutputShadowGenerations(CRenderManager& manager,
                                         uint64_t mailboxGeneration,
                                         uint64_t qualificationGeneration)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    manager.m_outputAuthorizationMailbox.m_mailboxGeneration = mailboxGeneration;
    manager.m_outputAuthorizationMailbox.m_qualificationGeneration = qualificationGeneration;
    manager.m_outputShadowObserver.m_qualificationGeneration = qualificationGeneration;
  }

  static void SetOutputShadowObservationGeneration(CRenderManager& manager, uint64_t generation)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    manager.m_outputShadowObserver.m_observationGeneration = generation;
  }

  static uint8_t OutputShadowDeferredDiagnostics(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputShadowDeferredDiagnostics;
  }

  static uint64_t OutputShadowObservationGeneration(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputShadowObserver.m_observationGeneration;
  }

  static uint64_t OutputShadowQualificationGeneration(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_outputShadowMutex);
    return manager.m_outputAuthorizationMailbox.QualificationGeneration();
  }

  static void ConfigurePool(CRenderManager& manager, int size)
  {
    manager.m_acceptingPresentations = true;
    manager.m_admissionClosurePendingRevocation = false;
    manager.SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::RUNNING);
    manager.m_QueueSize = size;
    manager.m_current = RenderFrameHandle::ReservedPresentation();
    manager.m_past = {};
    manager.m_queued.clear();

    for (auto& slot : manager.m_slots)
      slot = {};

    for (auto& handle : manager.m_backendHandles)
      handle = {};

    for (int index = 1; index < size; ++index)
      manager.m_slots[index].state = CRenderManager::RenderSlotState::FREE;
  }

  static void SetSubmitting(CRenderManager& manager, const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state = CRenderManager::RenderSlotState::SUBMITTING;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
  }

  static void SetQueuedState(CRenderManager& manager, int index)
  {
    manager.m_slots[index].state = CRenderManager::RenderSlotState::QUEUED;
  }

  static void SetSlotPresentation(
      CRenderManager& manager,
      int index,
      const std::optional<CRenderManager::PresentationFrame>& frame)
  {
    manager.m_slots[index].presentation = frame;
  }

  static void SetBackendHandle(CRenderManager& manager,
                               int index,
                               const RenderFrameHandle& handle)
  {
    manager.m_backendHandles[index] = handle;
  }

  static bool SlotIsQueued(const CRenderManager& manager, int index)
  {
    return manager.m_slots[index].state == CRenderManager::RenderSlotState::QUEUED;
  }

  static std::optional<RenderFrameHandle> SlotPresentationHandle(
      const CRenderManager& manager,
      int index)
  {
    if (!manager.m_slots[index].presentation.has_value())
      return std::nullopt;

    return manager.m_slots[index].presentation->handle;
  }

  static RenderFrameHandle BackendHandle(const CRenderManager& manager, int index)
  {
    return manager.m_backendHandles[index];
  }

  static bool CancelSubmission(CRenderManager& manager,
                               const CRenderManager::PresentationFrame& frame)
  {
    return manager.CancelSubmission(frame);
  }

  static bool CancelReservation(CRenderManager& manager,
                                const CRenderManager::PresentationReservation& reservation)
  {
    const auto frame = manager.GetSlotPresentation(reservation.handle,
                                                   CRenderManager::RenderSlotState::SUBMITTING);
    return frame.has_value() && manager.CancelSubmission(*frame);
  }

  static bool IsSubmitting(const CRenderManager& manager,
                           const CRenderManager::PresentationReservation& reservation)
  {
    const auto& slot = manager.m_slots[reservation.handle.index];
    return slot.state == CRenderManager::RenderSlotState::SUBMITTING &&
           slot.presentation.has_value() && slot.presentation->handle == reservation.handle &&
           slot.presentation->identity.epoch == reservation.identity.epoch &&
           slot.presentation->identity.sequence == reservation.identity.sequence &&
           slot.presentation->identity.timelineGeneration ==
               reservation.identity.timelineGeneration;
  }

  static std::optional<SubmissionSnapshot> SubmittingPresentation(
      CRenderManager& manager, const RenderFrameHandle& handle)
  {
    const auto frame = manager.GetSlotPresentation(
        handle, CRenderManager::RenderSlotState::SUBMITTING);
    if (!frame)
      return std::nullopt;
    return SubmissionSnapshot{frame->identity, frame->handle, frame->workTicket};
  }

  static KODI::VIDEO::VideoColorPolicySnapshots PublishedColorSnapshots(
      const CRenderManager& manager)
  {
    return *manager.m_colorPolicySnapshotOwner.GetPublished();
  }

  static KODI::VIDEO::VideoColorPolicySnapshotAuthorityState PolicyInputAuthorityState(
      const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.m_colorPolicySnapshotOwner.GetAuthorityState();
  }

  static KODI::VIDEO::VideoColorPolicySnapshots PublishColorSnapshots(
      CRenderManager& manager, KODI::VIDEO::VideoColorPolicySnapshots candidate)
  {
    return manager.m_colorPolicySnapshotOwner.Publish(std::move(candidate));
  }

  static void SetRetiring(CRenderManager& manager, const CRenderManager::PresentationFrame& frame)
  {
    auto& slot = manager.m_slots[frame.handle.index];
    slot.state = CRenderManager::RenderSlotState::RETIRING;
    slot.presentation = frame;
    slot.retirementReason =
        CRenderManager::RendererRetirementReason::PRESENTATION_SUPERSEDED;
    const auto now = std::chrono::steady_clock::now();
    slot.retiringSince = now;
    slot.lastStatusChange = now;
    slot.lastProgress = now;
    slot.lastReleasePoll = {};
    slot.releasePollCount = 0;
    slot.progressSequence = 1;
    slot.lastReleaseStatus = RendererReleaseStatus::PENDING;
    slot.hasReleaseStatus = false;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
  }

  static CRenderManager::RetirementLivenessSnapshot RetirementLiveness(
      const CRenderManager& manager,
      std::chrono::steady_clock::time_point now,
      const CRenderManager::RetirementLivenessThresholds& thresholds)
  {
    return manager.GetRetirementLivenessSnapshot(now, thresholds);
  }

  static void SetRetirementLivenessTimes(CRenderManager& manager,
                                         const RenderFrameHandle& handle,
                                         std::chrono::steady_clock::time_point retiringSince,
                                         std::chrono::steady_clock::time_point lastProgress,
                                         std::chrono::steady_clock::time_point lastPoll)
  {
    auto& slot = manager.m_slots[handle.index];
    ASSERT_EQ(slot.state, CRenderManager::RenderSlotState::RETIRING);
    ASSERT_TRUE(slot.presentation.has_value());
    ASSERT_EQ(slot.presentation->handle, handle);
    slot.retiringSince = retiringSince;
    slot.lastProgress = lastProgress;
    slot.lastReleasePoll = lastPoll;
  }

  static bool RecordReleasePoll(CRenderManager& manager,
                                const Frame& frame,
                                RendererReleaseStatus status,
                                std::chrono::steady_clock::time_point now)
  {
    return manager.RecordRetirementReleasePollLocked(frame, status, now);
  }

  static void SetCurrent(CRenderManager& manager, const CRenderManager::PresentationFrame& frame)
  {
    auto selected = frame;
    if (selected.workTicket)
    {
      selected.presentationEligibility =
          KODI::VIDEO::VideoPresentationEligibilityState::ELIGIBLE;
      selected.presentationEligibilityReason =
          KODI::VIDEO::VideoPresentationEligibilityReason::SCHEDULER_CURRENT;
    }
    manager.m_slots[frame.handle.index].state = CRenderManager::RenderSlotState::PRESENT_CURRENT;
    manager.m_slots[frame.handle.index].presentation = std::move(selected);
    manager.m_backendHandles[frame.handle.index] = frame.handle;
    manager.m_current = frame.handle;
  }

  static void SetBobFieldPresentStep(CRenderManager& manager, uint8_t ordinal)
  {
    manager.m_presentstep = ordinal == 0 ? CRenderManager::PRESENT_FRAME
                                         : CRenderManager::PRESENT_FRAME2;
    if (!manager.m_current.QueueIndexValid(manager.m_QueueSize))
      return;
    auto& current = manager.m_slots[manager.m_current.index].presentation;
    if (!current || current->presentMethod != CRenderManager::PRESENT_METHOD_BOB ||
        !current->workTicket)
      return;
    const auto sample = KODI::VIDEO::ResolveVideoFieldExecutionSample(
        current->fieldRequirement, current->identity, ordinal);
    if (!sample)
      return;
    current->selectedFieldSample = *sample;
    current->selectedFieldOutputOperation =
        KODI::VIDEO::MakeVideoFieldOutputOperationIdentity(
            current->fieldRequirement, current->identity,
            current->workTicket->rendererExecutionGeneration,
            current->workTicket->runtimeGeneration, ordinal);
  }

  static void SetPast(CRenderManager& manager, const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state = CRenderManager::RenderSlotState::PRESENT_PAST;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
    manager.m_past = frame.handle;
  }

  static void SetQueued(CRenderManager& manager, const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state = CRenderManager::RenderSlotState::QUEUED;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
    manager.m_queued.push_back(frame.handle);
  }

  static int CommitQueued(CRenderManager& manager,
                           const CRenderManager::PresentationFrame& frame)
  {
    std::unique_lock lock(manager.m_presentlock);
    return static_cast<int>(manager.TransitionSlot(
        frame, CRenderManager::RenderSlotState::SUBMITTING,
        CRenderManager::RenderSlotState::QUEUED,
        CRenderManager::RenderSlotTransitionReason::SUBMISSION_ACCEPTED));
  }

  static std::vector<RenderFrameHandle> QueuedHandles(const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return {manager.m_queued.begin(), manager.m_queued.end()};
  }

  static std::optional<CRenderManager::PresentationFrame> QueuedPresentation(
      const CRenderManager& manager, const RenderFrameHandle& handle)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.GetSlotPresentation(handle, CRenderManager::RenderSlotState::QUEUED);
  }

  static void Apply(CRenderManager& manager,
                    const RenderFlushRequest& request,
                    const RendererFlushResult& result)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> revocation;
    {
      std::unique_lock stateLock(manager.m_statelock);
      std::unique_lock presentationLock(manager.m_presentlock);
      std::unique_lock dataLock(manager.m_datalock);
      revocation = manager.PrepareRendererFlushLocked(request);
    }
    ASSERT_TRUE(revocation);
    manager.ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
    {
      std::unique_lock stateLock(manager.m_statelock);
      std::unique_lock presentationLock(manager.m_presentlock);
      std::unique_lock dataLock(manager.m_datalock);
      manager.ApplyRendererFlushResult(result);
    }
  }

  static void DrainRetirements(CRenderManager& manager, CBaseRenderer* renderer)
  {
    std::unique_lock lifecycleLock(manager.m_rendererLifecycleMutex);
    manager.DrainRendererRetirementNotifications(renderer);
  }

  static void CompleteFlushRetirements(CRenderManager& manager,
                                       const RendererFlushResult& result)
  {
    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);
    std::unique_lock dataLock(manager.m_datalock);
    manager.ApplyRendererFlushResult(result);
  }

  static bool RetirePresentation(
      CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame,
      CRenderManager::RendererRetirementReason reason)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.RetirePresentationFrame(frame, reason);
  }

  static bool RetirementNotificationPending(
      const CRenderManager& manager,
      const RenderFrameHandle& handle)
  {
    const auto& slot = manager.m_slots[handle.index];

    return slot.state == CRenderManager::RenderSlotState::RETIRING &&
           slot.presentation.has_value() &&
           slot.presentation->handle == handle &&
           slot.retirementNotificationPending;
  }

  static uint64_t PhysicallyCompletedGeneration(
      const CRenderManager& manager,
      int index)
  {
    return manager.m_slots[index].physicallyCompletedGeneration;
  }

  static bool IsFree(const CRenderManager& manager, int index)
  {
    return manager.m_slots[index].state == CRenderManager::RenderSlotState::FREE &&
           !manager.m_slots[index].presentation.has_value() &&
           manager.m_backendHandles[index] == RenderFrameHandle{};
  }

  static bool IsRetiring(const CRenderManager& manager, const RenderFrameHandle& handle)
  {
    const auto& slot = manager.m_slots[handle.index];
    return slot.state == CRenderManager::RenderSlotState::RETIRING &&
           slot.presentation.has_value() && slot.presentation->handle == handle &&
           manager.m_backendHandles[handle.index] == handle;
  }

  static bool WaitForRetiring(CRenderManager& manager,
                              const RenderFrameHandle& handle,
                              std::chrono::milliseconds timeout)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.m_presentevent.wait(
        lock, timeout,
        [&manager, &handle] { return IsRetiring(manager, handle); });
  }

  static bool IsCurrent(const CRenderManager& manager, const RenderFrameHandle& handle)
  {
    const auto& slot = manager.m_slots[handle.index];
    return manager.m_current == handle &&
           slot.state == CRenderManager::RenderSlotState::PRESENT_CURRENT &&
           slot.presentation.has_value() && slot.presentation->handle == handle;
  }

  static int CountTransient(const CRenderManager& manager)
  {
    return manager.CountSlots(CRenderManager::RenderSlotState::SUBMITTING) +
           manager.CountSlots(CRenderManager::RenderSlotState::RETIRING);
  }

  static bool HasPresentationReferences(const CRenderManager& manager)
  {
    return !manager.m_queued.empty() || manager.m_current.HasGeneration() ||
           manager.m_past.HasGeneration();
  }

  static bool PausedPresentationSatisfied(const CRenderManager& manager,
                                          const VideoPictureIdentity& identity,
                                          CRenderManager::PresentationRequestType request)
  {
    return manager.IsPausedPresentationSatisfied(identity, request);
  }

  static bool SupportsPresentationHistory(const CRenderInfo& info)
  {
    return CRenderManager::SupportsPresentationHistory(info);
  }

  static uint64_t NextGeneration(const CRenderManager& manager)
  {
    return manager.m_nextPictureGeneration;
  }

  static void SetNextGeneration(CRenderManager& manager, uint64_t generation)
  {
    manager.m_nextPictureGeneration = generation;
  }

  static bool ReconcileForReplacement(CRenderManager& manager,
                                      const RendererFlushResult& result)
  {
    std::unique_lock lifecycleLock(manager.m_rendererLifecycleMutex);
    std::optional<CRenderManager::AuthorityRevocationSnapshot> revocation;
    CBaseRenderer* renderer{nullptr};

    {
      std::unique_lock stateLock(manager.m_statelock);
      std::unique_lock presentationLock(manager.m_presentlock);
      std::unique_lock dataLock(manager.m_datalock);

      renderer = manager.m_pRenderer;
      revocation =
          manager.PrepareRendererFlushLocked({RenderFlushReason::RECONFIGURE});
    }

    if (!revocation)
      return false;
    manager.ExecuteAuthorityRevocationFanoutUnlocked(*revocation, renderer);

    // Mirror Configure(): a frame may already be RETIRING with an outstanding
    // logical retirement notification before replacement begins. That exact
    // notification must be acknowledged before physical release is polled.
    if (renderer)
      manager.DrainRendererRetirementNotifications(renderer);

    return manager.ReconcileRendererForReplacement(result);
  }

  static void SetConfigurationResult(CRenderManager& manager, bool configured)
  {
    manager.SetConfigurationResult(configured);
  }

  static bool ReconcileShutdown(
      CRenderManager& manager,
      size_t maxAttempts,
      const std::function<RendererFlushResult()>& flush,
      const std::function<bool()>& waitForRetry)
  {
    return manager.ReconcileRendererShutdown(
        maxAttempts,
        [&flush](CBaseRenderer*) { return flush(); },
        waitForRetry);
  }

  static bool HasUnresolvedPhysicalOwnership(const CRenderManager& manager)
  {
    return manager.HasUnresolvedPhysicalOwnership();
  }

  static CRenderManager::ShutdownPhysicalOwnershipScan ShutdownPhysicalOwnershipScan(
      const CRenderManager& manager)
  {
    return manager.ScanShutdownPhysicalOwnershipLocked();
  }

  static CRenderManager::PhysicalOwnershipCensus PhysicalOwnershipCensus(
      CRenderManager& manager,
      const RendererPhysicalOwnershipCensus& rendererCensus = {})
  {
    std::unique_lock presentationLock(manager.m_presentlock);
    return manager.BuildPhysicalOwnershipCensusLocked(rendererCensus);
  }

  static bool DeleteRenderer(CRenderManager& manager)
  {
    return manager.DeleteRendererWithLifecycleAuthority(true);
  }

  static void SetTerminalShutdownPending(CRenderManager& manager, bool pending)
  {
    manager.m_terminalShutdownPending = pending;
  }

  static bool IsPlaybackStartAllowed(const CRenderManager& manager)
  {
    return manager.IsPlaybackStartAllowed();
  }

  static int ClassifyTerminalOwnership(
      bool hasRenderer, const CRenderManager::PhysicalOwnershipCensus& census)
  {
    return static_cast<int>(
        CRenderManager::ClassifyTerminalOwnership(hasRenderer, census));
  }

  static int QuiescentTerminalOwnership()
  {
    return static_cast<int>(
        CRenderManager::TerminalOwnershipDisposition::QUIESCENT);
  }

  static int ContainedTerminalOwnership()
  {
    return static_cast<int>(
        CRenderManager::TerminalOwnershipDisposition::CONTAINED_UNRESOLVED);
  }

  static int ProcessFatalTerminalOwnership()
  {
    return static_cast<int>(
        CRenderManager::TerminalOwnershipDisposition::PROCESS_FATAL);
  }

  static bool RequiresTerminalDestructorFailure(int disposition)
  {
    return CRenderManager::RequiresTerminalDestructorFailure(
        static_cast<CRenderManager::TerminalOwnershipDisposition>(disposition));
  }

  static bool RequiresTerminalOwnershipTransfer(int disposition)
  {
    return CRenderManager::RequiresTerminalOwnershipTransfer(
        static_cast<CRenderManager::TerminalOwnershipDisposition>(disposition));
  }

  static bool TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus status)
  {
    return CRenderManager::IsTerminalOwnershipTransferAcknowledged(status);
  }

  static bool RendererLifecycleMutationAllowed(bool isProcessThread)
  {
    return CRenderManager::RendererLifecycleMutationAllowed(isProcessThread);
  }

  static bool IsPreparedRendererExecutionCurrent(uint64_t preparedGeneration,
                                                 uint64_t currentGeneration)
  {
    return CRenderManager::IsPreparedRendererExecutionCurrent(preparedGeneration,
                                                               currentGeneration);
  }

  static bool IsUnconfigured(const CRenderManager& manager)
  {
    return manager.m_renderState == CRenderManager::STATE_UNCONFIGURED;
  }

  static std::optional<KODI::VIDEO::PresentationSchedulerSnapshot> SchedulerSnapshot(
      CRenderManager& manager,
      double frameDuration = 40.0,
      const KODI::VIDEO::ClockCorrectionRequest& correction = {})
  {
    return manager.BuildPresentationSchedulerSnapshot(manager.m_dvdClock.GetTimingSnapshot(),
                                                      frameDuration, 0.0, correction);
  }

  static int ApplySchedulerDecision(CRenderManager& manager,
                                    const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
                                    const KODI::VIDEO::PresentationDecision& decision)
  {
    const int result = static_cast<int>(manager.ApplySchedulerDecision(snapshot, decision));
    manager.DrainOutputShadowMailbox();
    return result;
  }

  static SchedulerApplication ApplyValidatedSchedulerDecision(
      CRenderManager& manager,
      const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
      const KODI::VIDEO::PresentationDecision& decision)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> revocation;
    int result;
    {
      std::unique_lock lock(manager.m_presentlock);
      result =
          static_cast<int>(manager.ApplyValidatedSchedulerDecision(snapshot, decision, revocation));
    }
    SchedulerApplication application{result, std::nullopt};
    if (revocation)
    {
      application.revocation = Facts(*revocation);
      manager.ExecuteAuthorityRevocationFanoutUnlocked(*revocation);
    }
    return application;
  }

  static int Applied()
  {
    return static_cast<int>(CRenderManager::SchedulerApplicationResult::APPLIED);
  }

  static int NoAction()
  {
    return static_cast<int>(CRenderManager::SchedulerApplicationResult::NO_ACTION);
  }

  static int TransitionSuccess()
  {
    return static_cast<int>(CRenderManager::RenderSlotTransitionResult::SUCCESS);
  }

  static int StaleTiming()
  {
    return static_cast<int>(CRenderManager::SchedulerApplicationResult::STALE_TIMING);
  }

  static int StalePresentationState()
  {
    return static_cast<int>(CRenderManager::SchedulerApplicationResult::STALE_PRESENTATION_STATE);
  }

  static int StaleHandle()
  {
    return static_cast<int>(CRenderManager::SchedulerApplicationResult::STALE_HANDLE);
  }

  static int TransitionRejected()
  {
    return static_cast<int>(CRenderManager::SchedulerApplicationResult::TRANSITION_REJECTED);
  }

  static void SetRecoveryIntent(CRenderManager& manager, bool recovery)
  {
    if (manager.m_queued.empty())
      return;
    auto& slot = manager.m_slots[manager.m_queued.front().index];
    if (slot.presentation.has_value())
    {
      slot.presentation->request = recovery ? CRenderManager::PresentationRequestType::RECOVERY
                                            : CRenderManager::PresentationRequestType::NORMAL;
    }
  }

  static void SetForceNext(CRenderManager& manager, bool force) { manager.m_forceNext = force; }

  static bool ForceNext(const CRenderManager& manager) { return manager.m_forceNext; }

  static bool HasRecoveryIntent(const CRenderManager& manager)
  {
    if (manager.m_queued.empty())
      return false;
    const auto& slot = manager.m_slots[manager.m_queued.front().index];
    return slot.presentation.has_value() &&
           slot.presentation->request == CRenderManager::PresentationRequestType::RECOVERY;
  }

  static CRenderManager::PresentationRequestType Request(const CRenderManager& manager,
                                                         const RenderFrameHandle& handle)
  {
    return manager.m_slots[handle.index].presentation->request;
  }

  static size_t QueuedCount(const CRenderManager& manager) { return manager.m_queued.size(); }

  static bool IsQueued(const CRenderManager& manager, const RenderFrameHandle& handle)
  {
    return manager.GetSlotPresentation(handle, CRenderManager::RenderSlotState::QUEUED).has_value();
  }

  static std::optional<CRenderManager::PresentationFrame> Presentation(
      const CRenderManager& manager,
      const RenderFrameHandle& handle,
      CRenderManager::RenderSlotState expected)
  {
    return manager.GetSlotPresentation(handle, expected);
  }

  static std::optional<CRenderManager::PresentationFrame> Queued(const CRenderManager& manager,
                                                                 const RenderFrameHandle& handle)
  {
    return Presentation(manager, handle, CRenderManager::RenderSlotState::QUEUED);
  }

  static std::optional<CRenderManager::PresentationFrame> Submitting(
      const CRenderManager& manager, const RenderFrameHandle& handle)
  {
    return Presentation(manager, handle, CRenderManager::RenderSlotState::SUBMITTING);
  }

  static std::optional<CRenderManager::PresentationFrame> Current(
      const CRenderManager& manager, const RenderFrameHandle& handle)
  {
    return Presentation(manager, handle, CRenderManager::RenderSlotState::PRESENT_CURRENT);
  }

  static std::optional<CRenderManager::PresentationFrame> Retiring(const CRenderManager& manager,
                                                                   const RenderFrameHandle& handle)
  {
    return Presentation(manager, handle, CRenderManager::RenderSlotState::RETIRING);
  }

  static void AliasCurrentTo(CRenderManager& manager, const RenderFrameHandle& handle)
  {
    manager.m_current = handle;
  }

  static std::unique_lock<CCriticalSection> LockPresentation(CRenderManager& manager)
  {
    return std::unique_lock<CCriticalSection>(manager.m_presentlock);
  }

  static void SetQueuedLocked(CRenderManager& manager,
                              const CRenderManager::PresentationFrame& frame)
  {
    std::unique_lock lock(manager.m_presentlock);
    SetQueued(manager, frame);
  }

  struct ClockSyncState
  {
    KODI::VIDEO::CircularPhaseAccumulator phaseErrors;
    double syncOffset;
    bool enabled;
  };

  static ClockSyncState GetClockSyncState(const CRenderManager& manager)
  {
    return {manager.m_clockSync.m_phaseErrors,
            manager.m_clockSync.m_syncOffset, manager.m_clockSync.m_enabled};
  }

  static void SetClockSyncState(CRenderManager& manager, const ClockSyncState& state)
  {
    manager.m_clockSync.m_phaseErrors = state.phaseErrors;
    manager.m_clockSync.m_syncOffset = state.syncOffset;
    manager.m_clockSync.m_enabled = state.enabled;
  }

  static int ApplySchedulerDecisionWithClockSyncProposal(
      CRenderManager& manager,
      const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
      const KODI::VIDEO::PresentationDecision& decision,
      const ClockSyncState& proposal)
  {
    CRenderManager::CClockSync proposedClockSync{
        proposal.phaseErrors, proposal.syncOffset, proposal.enabled};
    return static_cast<int>(
        manager.ApplySchedulerDecision(snapshot, decision, &proposedClockSync));
  }

  static int EvaluateAndApplySchedulerSnapshot(
      CRenderManager& manager, const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot)
  {
    return static_cast<int>(manager.EvaluateAndApplySchedulerSnapshot(snapshot));
  }

  static uint64_t SchedulerEvaluationCount(const CRenderManager& manager)
  {
    return manager.m_schedulerEvaluationCount;
  }

  static CRenderManager::SchedulerCycleDiagnostic Diagnostic(
      const CRenderManager& manager,
      const KODI::VIDEO::PresentationSchedulerSnapshot& snapshot,
      const KODI::VIDEO::PresentationDecision& decision)
  {
    return manager.BuildSchedulerCycleDiagnostic(
        snapshot, decision, CRenderManager::SchedulerApplicationResult::NO_ACTION);
  }

  static int DiagnosticApplicationResult(const CRenderManager::SchedulerCycleDiagnostic& diagnostic)
  {
    return static_cast<int>(diagnostic.applicationResult);
  }

  static uint64_t LifecycleGeneration(const CRenderManager& manager)
  {
    return manager.m_schedulerLifecycleGeneration;
  }

  static KODI::VIDEO::PresentationLifecycleState Lifecycle(const CRenderManager& manager)
  {
    return manager.m_schedulerLifecycle;
  }

  static CRenderManager::PresentationFrame Current(const CRenderManager& manager)
  {
    return manager.GetCurrentPresentation();
  }

  static CRenderManager::PresentationFrame Past(const CRenderManager& manager)
  {
    return manager.GetPastPresentation();
  }

  static void SetConfigured(CRenderManager& manager, bool configured)
  {
    std::unique_lock lock(manager.m_statelock);
    manager.m_renderState = configured ? CRenderManager::STATE_CONFIGURED
                                       : CRenderManager::STATE_UNCONFIGURED;
  }

  static void PublishRendererCapabilities(
      CRenderManager& manager,
      const KODI::VIDEO::RendererPresentationCapabilities& capabilities)
  {
    std::unique_lock lock(manager.m_statelock);
    manager.m_publishedRendererCapabilities = capabilities;
  }

  static int SingleMethod() { return CRenderManager::PRESENT_METHOD_SINGLE; }
  static int BobMethod() { return CRenderManager::PRESENT_METHOD_BOB; }
  static int BlendMethod() { return CRenderManager::PRESENT_METHOD_BLEND; }

  static void ReplaceQueuedBackendGeneration(CRenderManager& manager,
                                             const CRenderManager::PresentationFrame& replacement)
  {
    manager.m_slots[replacement.handle.index].presentation = replacement;
    manager.m_backendHandles[replacement.handle.index] = replacement.handle;
  }

  static CRenderManager::PresentationResourceSnapshot Resources(CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.GetResourceSnapshotLocked();
  }

  static void CollectOutputPreparationProducerSnapshotsAfterRender(
      CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame)
  {
    manager.CollectOutputPreparationProducerSnapshotsAfterRender(frame);
  }

  static void PrepareQualifiedOutputTargetBeforePresentationAdmission(
      CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame)
  {
    manager.PrepareQualifiedOutputTargetBeforePresentationAdmission(frame);
  }

  static void PublishOutputPreparationProducerSnapshotsAfterRender(
      CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame,
      const KODI::VIDEO::OutputSurfacePreparationProducerSnapshot& surface,
      const KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot& target,
      const KODI::VIDEO::GuiCompositePreparationProducerSnapshot& gui)
  {
    manager.PublishOutputPreparationProducerSnapshotsAfterRender(
        frame, surface, target, gui);
  }

  static std::optional<KODI::VIDEO::OutputSurfacePreparationPublication>
  StoredSurfacePreparationPublication(const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    if (!manager.m_outputPreparationAuthority.Collector().m_surface)
      return std::nullopt;
    return manager.m_outputPreparationAuthority.Collector().m_surface->publication;
  }

  static std::optional<KODI::VIDEO::OutputImageDescriptionPreparationPublication>
  StoredMetadataPreparationPublication(const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    if (!manager.m_outputPreparationAuthority.Collector().m_metadata)
      return std::nullopt;
    return manager.m_outputPreparationAuthority.Collector().m_metadata->publication;
  }

  static std::optional<KODI::VIDEO::VideoRenderTargetPreparationPublication>
  StoredRenderTargetPreparationPublication(const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    if (!manager.m_outputPreparationAuthority.Collector().m_target)
      return std::nullopt;
    return manager.m_outputPreparationAuthority.Collector().m_target->publication;
  }

  static std::optional<KODI::VIDEO::GuiCompositePreparationPublication>
  StoredGuiPreparationPublication(const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    if (!manager.m_outputPreparationAuthority.Collector().m_gui)
      return std::nullopt;
    return manager.m_outputPreparationAuthority.Collector().m_gui->publication;
  }

  static uint64_t StoredRenderTargetSemanticGeneration(
      const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.m_outputPreparationAuthority.Collector().m_target
               ? manager.m_outputPreparationAuthority.Collector().m_target->semanticGeneration
               : 0;
  }

  static std::optional<uint64_t> StoredRenderTargetExecutionContextGeneration(
      const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.m_outputPreparationAuthority.StoredRenderTargetExecutionContextGeneration();
  }

  static bool HasExactStoredRenderTargetQualification(
      const CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame,
      uint64_t executionContextGeneration)
  {
    std::unique_lock lock(manager.m_presentlock);
    const KODI::VIDEO::OutputPresentationAuthorization authorization{
        KODI::VIDEO::OutputAuthorizationOwner::PRESENTATION,
        frame.identity,
        frame.handle,
        frame.colorPolicy.rendererGeneration,
        frame.colorPolicy.displayGeneration,
        frame.colorPolicy.settingsGeneration, std::nullopt};
    return manager.m_outputPreparationAuthority.HasExactRenderTargetQualification(
        authorization, executionContextGeneration);
  }

  static uint64_t TargetLogicalPublicationGeneration(
      const CRenderManager& manager)
  {
    return manager.m_outputPreparationTargetLogicalPublicationGeneration;
  }

  static bool SetRenderer(CRenderManager& manager, CBaseRenderer* renderer)
  {
    return manager.SetRendererForLifecycleTest(renderer, true);
  }

  static bool UnInit(CRenderManager& manager)
  {
    return manager.UnInit(CRenderManager::ProducersQuiesced{});
  }

  static bool TrySetRendererOffThread(CRenderManager& manager,
                                      CBaseRenderer* renderer)
  {
    return manager.SetRendererForLifecycleTest(renderer, false);
  }

  static bool UsesRenderer(const CRenderManager& manager, const CBaseRenderer* renderer)
  {
    return manager.m_pRenderer == renderer;
  }

  static uint64_t RendererExecutionGeneration(const CRenderManager& manager)
  {
    return manager.m_rendererExecutionGeneration;
  }

  static void SetActiveRenderMethod(CRenderManager& manager, int method)
  {
    manager.SetActiveRenderMethod(method);
  }

  static bool ConfigurationStillCurrent(const CRenderManager& manager)
  {
    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);
    return manager.IsConfigurationStillCurrentLocked();
  }

  static void SetConfigurationTransactionState(CRenderManager& manager, bool current)
  {
    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);
    manager.m_renderState = current ? CRenderManager::STATE_CONFIGURING
                                    : CRenderManager::STATE_UNCONFIGURED;
    manager.m_acceptingPresentations = current;
    manager.SetSchedulerLifecycleLocked(
        current ? KODI::VIDEO::PresentationLifecycleState::RECONFIGURING
                : KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
  }

  static void PrepareRenderThreadConfigurationForTest(
      CRenderManager& manager,
      const VideoPicture& picture,
      float fps = 0.0F,
      unsigned int orientation = 0,
      int buffers = 3)
  {
    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);

    manager.m_terminalShutdownPending = false;
    manager.m_pRenderer = nullptr;
    manager.m_publishedRendererCapabilities.reset();

    manager.m_picture.SetParams(picture);
    manager.m_fps = fps;
    manager.m_orientation = orientation;
    manager.m_NumberBuffers = buffers;

    manager.m_renderState = CRenderManager::STATE_CONFIGURING;
    manager.m_acceptingPresentations = true;
    manager.m_admissionClosurePendingRevocation = false;
    manager.m_bRenderGUI = true;

    manager.m_pConfigPicture = std::make_unique<VideoPicture>();
    manager.m_pConfigPicture->CopyRef(picture);

    manager.SetSchedulerLifecycleLocked(
        KODI::VIDEO::PresentationLifecycleState::RECONFIGURING);
    manager.m_presentstep = CRenderManager::PRESENT_READY;
  }

  static bool RunRenderThreadConfigure(CRenderManager& manager)
  {
    return manager.Configure();
  }

  static bool HasPublishedRendererCapabilities(
      const CRenderManager& manager)
  {
    std::unique_lock stateLock(manager.m_statelock);
    return manager.m_publishedRendererCapabilities.has_value();
  }

  static bool HasPublishedRenderer(const CRenderManager& manager)
  {
    std::unique_lock stateLock(manager.m_statelock);
    return manager.m_pRenderer != nullptr;
  }

  static uint64_t SourceLifetimeAuthorityGeneration(const CRenderManager& manager)
  {
    std::unique_lock lifecycleLock(manager.m_rendererLifecycleMutex);
    std::unique_lock stateLock(manager.m_statelock);
    return manager.m_sourceLifetimeAuthorityGeneration;
  }

  static bool RenderThreadConfigurePending(CRenderManager& manager)
  {
    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);
    return manager.m_renderState == CRenderManager::STATE_CONFIGURING &&
           manager.m_presentstep == CRenderManager::PRESENT_READY;
  }

  static void ConfigureFastPath(CRenderManager& manager,
                                CBaseRenderer* renderer,
                                const VideoPicture& picture,
                                unsigned int orientation,
                                int buffers)
  {
    ASSERT_TRUE(SetRenderer(manager, renderer));
    renderer->SetSemanticGeometryChangedCallback(
        [&manager](std::optional<KODI::VIDEO::VideoSemanticGeometryFacts> facts)
        { manager.ObserveSemanticGeometryFacts(facts); });
    const auto initialFacts = renderer->GetSemanticGeometryFacts();
    if (initialFacts)
      manager.ObserveSemanticGeometryFacts(initialFacts);

    std::unique_lock stateLock(manager.m_statelock);
    std::unique_lock presentationLock(manager.m_presentlock);
    manager.m_picture.SetParams(picture);
    manager.m_orientation = orientation;
    manager.m_NumberBuffers = buffers;
    manager.m_renderState = CRenderManager::STATE_CONFIGURED;
    manager.m_bRenderGUI = true;
    manager.m_acceptingPresentations = true;
    manager.SetSchedulerLifecycleLocked(KODI::VIDEO::PresentationLifecycleState::RUNNING);
  }

  static void ObserveInitialSemanticGeometry(CRenderManager& manager,
                                             CBaseRenderer& renderer)
  {
    renderer.SetSemanticGeometryChangedCallback(
        [&manager](std::optional<KODI::VIDEO::VideoSemanticGeometryFacts> facts)
        { manager.ObserveSemanticGeometryFacts(facts); });
    if (const auto facts = renderer.GetSemanticGeometryFacts())
      manager.ObserveSemanticGeometryFacts(facts);
  }

  static std::optional<KODI::VIDEO::VideoSemanticGeometrySnapshot> SemanticGeometry(
      const CRenderManager& manager)
  {
    return manager.GetAuthoritativeSemanticGeometry();
  }

  static void SetPresentationLifecycleLocked(
      CRenderManager& manager,
      KODI::VIDEO::PresentationLifecycleState lifecycle,
      bool accepting)
  {
    manager.m_acceptingPresentations = accepting;
    manager.SetSchedulerLifecycleLocked(lifecycle);
  }

  static void SetRenderGUILocked(CRenderManager& manager, bool renderGUI)
  {
    manager.m_bRenderGUI = renderGUI;
  }

  static CRenderManager::ProducerBlockReason ClassifyProducerBlock(
      bool admissionOpen, size_t reservationSlots, RendererSubmissionCapacity backendCapacity)
  {
    return CRenderManager::ClassifyProducerBlock(admissionOpen, reservationSlots, backendCapacity);
  }

  static CRenderManager::PictureSubmissionResult ClassifySubmissionResult(
      RendererSubmissionStatus status)
  {
    return CRenderManager::ClassifySubmissionResult(status);
  }

  static uint64_t NextVideoWorkTicketIdentity(const CRenderManager& manager)
  {
    return manager.m_nextVideoWorkTicketIdentity;
  }

  static bool CompleteRetirement(CRenderManager& manager,
                                 const CRenderManager::PresentationFrame& frame)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.ReleaseRetiringFrame(frame);
  }
  static bool ValidateOwnershipForTest(CRenderManager& manager, const char* context)
  {
    std::optional<CRenderManager::AuthorityRevocationSnapshot> revocation;
    {
      std::unique_lock lock(manager.m_presentlock);
      const auto registry = manager.ValidateSlotRegistry();
      const auto views = manager.ValidateCompatibilityViews();

      if (registry.IsValid() && views.IsValid())
        return true;

      revocation = manager.ContainOwnershipCorruption(context, registry, views);
    }

    if (revocation)
      manager.ExecuteAuthorityRevocationFanoutUnlocked(*revocation);

    return false;
  }

  static bool OwnershipInvariantFailed(const CRenderManager& manager)
  {
    return manager.m_ownershipInvariantFailed;
  }

  static bool AdmissionOpen(const CRenderManager& manager)
  {
    return manager.m_acceptingPresentations;
  }

  static bool HasReusableSlot(const CRenderManager& manager)
  {
    return manager.FindFreeSlotIndex().has_value();
  }

  static void AddQueuedReference(CRenderManager& manager, const RenderFrameHandle& handle)
  {
    manager.m_queued.push_back(handle);
  }

  static void ClearQueuedReferences(CRenderManager& manager)
  {
    manager.m_queued.clear();
  }

  static void SetSecondCurrent(CRenderManager& manager,
                               const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state = CRenderManager::RenderSlotState::PRESENT_CURRENT;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
  }

  static void SetSecondPast(CRenderManager& manager,
                            const CRenderManager::PresentationFrame& frame)
  {
    manager.m_slots[frame.handle.index].state = CRenderManager::RenderSlotState::PRESENT_PAST;
    manager.m_slots[frame.handle.index].presentation = frame;
    manager.m_backendHandles[frame.handle.index] = frame.handle;
  }

  static void ResetAfterOwnershipValidationTest(CRenderManager& manager, int size)
  {
    manager.m_ownershipInvariantFailed = false;
    ConfigurePool(manager, size);
  }

  struct OwnershipModelSnapshot
  {
    std::vector<int> states;
    std::vector<RenderFrameHandle> queued;
    RenderFrameHandle current;
    RenderFrameHandle past;
  };

  static OwnershipModelSnapshot OwnershipSnapshot(const CRenderManager& manager)
  {
    OwnershipModelSnapshot snapshot;
    snapshot.states.reserve(manager.m_QueueSize);
    for (int index = 0; index < manager.m_QueueSize; ++index)
      snapshot.states.push_back(static_cast<int>(manager.m_slots[index].state));
    snapshot.queued.assign(manager.m_queued.begin(), manager.m_queued.end());
    snapshot.current = manager.m_current;
    snapshot.past = manager.m_past;
    return snapshot;
  }

  static int UnavailableState()
  {
    return static_cast<int>(CRenderManager::RenderSlotState::UNAVAILABLE);
  }
  static int FreeState() { return static_cast<int>(CRenderManager::RenderSlotState::FREE); }
  static int SubmittingState()
  {
    return static_cast<int>(CRenderManager::RenderSlotState::SUBMITTING);
  }
  static int QueuedState() { return static_cast<int>(CRenderManager::RenderSlotState::QUEUED); }
  static int CurrentState()
  {
    return static_cast<int>(CRenderManager::RenderSlotState::PRESENT_CURRENT);
  }
  static int PastState()
  {
    return static_cast<int>(CRenderManager::RenderSlotState::PRESENT_PAST);
  }
  static int RetiringState()
  {
    return static_cast<int>(CRenderManager::RenderSlotState::RETIRING);
  }

  static bool ReserveModelFrame(CRenderManager& manager,
                                const CRenderManager::PresentationFrame& frame)
  {
    manager.m_backendHandles[frame.handle.index] = frame.handle;
    return manager.TransitionSlot(frame, CRenderManager::RenderSlotState::FREE,
                                  CRenderManager::RenderSlotState::SUBMITTING,
                                  CRenderManager::RenderSlotTransitionReason::SUBMISSION_RESERVATION) ==
           CRenderManager::RenderSlotTransitionResult::SUCCESS;
  }

  static bool QueueModelFrame(CRenderManager& manager,
                              const CRenderManager::PresentationFrame& frame)
  {
    return manager.TransitionSlot(frame, CRenderManager::RenderSlotState::SUBMITTING,
                                  CRenderManager::RenderSlotState::QUEUED,
                                  CRenderManager::RenderSlotTransitionReason::SUBMISSION_ACCEPTED) ==
           CRenderManager::RenderSlotTransitionResult::SUCCESS;
  }

  static bool RetireModelFrame(CRenderManager& manager,
                               const CRenderManager::PresentationFrame& frame)
  {
    return manager.RetirePresentationFrame(
        frame, CRenderManager::RendererRetirementReason::PRESENTATION_SUPERSEDED);
  }

  static bool RetireModelFrameForShutdown(
      CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame)
  {
    return manager.RetirePresentationFrame(
        frame, CRenderManager::RendererRetirementReason::SHUTDOWN);
  }

  static int RetirementReason(const CRenderManager& manager, int index)
  {
    return static_cast<int>(manager.m_slots[index].retirementReason);
  }

  static int NoRetirementReason()
  {
    return static_cast<int>(CRenderManager::RendererRetirementReason::NONE);
  }

  static int SupersededRetirementReason()
  {
    return static_cast<int>(
        CRenderManager::RendererRetirementReason::PRESENTATION_SUPERSEDED);
  }

  static int ShutdownRetirementReason()
  {
    return static_cast<int>(CRenderManager::RendererRetirementReason::SHUTDOWN);
  }

  static int FrameRealizationFailedRetirementReason()
  {
    return static_cast<int>(
        CRenderManager::RendererRetirementReason::FRAME_REALIZATION_FAILED);
  }

  static bool HandleRealizationResult(
      CRenderManager& manager,
      const RendererFrameRealizationResult& result)
  {
    return manager.HandleRendererFrameRealizationResult(result);
  }

  static const auto& RuntimeQualificationRecords(const CRenderManager& manager)
  {
    return manager.m_runtimeQualificationProbe.Records();
  }

  static uint64_t RuntimeQualificationSessionId(const CRenderManager& manager)
  {
    return manager.m_runtimeQualificationSessionId;
  }

  static void PublishRuntimeQualification(
      CRenderManager& manager,
      const KODI::VIDEO::VideoRuntimeQualificationEvidence& evidence)
  {
    manager.PublishVideoRuntimeQualification(evidence);
  }

  static std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>
  PublishStableOutputAuthorizationCommand(
      CRenderManager& manager,
      KODI::VIDEO::CurrentOutputAuthorizationCommand command)
  {
    if (manager.m_outputAuthorizationMailbox.Publish(std::move(command)) !=
        KODI::VIDEO::CurrentOutputMailboxResult::PUBLISHED)
    {
      return std::nullopt;
    }

    const auto event = manager.m_outputAuthorizationMailbox.Take();
    if (!event)
      return std::nullopt;

    const auto observation =
        manager.m_outputShadowObserver.Observe(
            *event, manager.m_outputAuthorizationMailbox.QualificationGeneration());
    (void)observation;

    return manager.m_outputShadowObserver.CurrentCommand();
  }

  static int PresentStep(const CRenderManager& manager)
  {
    return static_cast<int>(manager.m_presentstep);
  }

  static int PresentIdleStep()
  {
    return static_cast<int>(CRenderManager::PRESENT_IDLE);
  }


  static int PresentReadyStep()
  {
    return static_cast<int>(CRenderManager::PRESENT_READY);
  }

  static void SetNoRetirementReason(CRenderManager& manager, int index)
  {
    manager.m_slots[index].retirementReason =
        CRenderManager::RendererRetirementReason::NONE;
  }

  static void SetSupersededRetirementReason(CRenderManager& manager, int index)
  {
    manager.m_slots[index].retirementReason =
        CRenderManager::RendererRetirementReason::PRESENTATION_SUPERSEDED;
  }

  static bool CompleteModelFrame(CRenderManager& manager,
                                 const CRenderManager::PresentationFrame& frame)
  {
    return manager.ReleaseRetiringFrame(frame);
  }

  static bool RetiringCanRegainPresentationAuthority(
      CRenderManager& manager,
      const CRenderManager::PresentationFrame& frame)
  {
    const bool queued =
        manager.TransitionSlot(frame, CRenderManager::RenderSlotState::RETIRING,
                               CRenderManager::RenderSlotState::QUEUED,
                               CRenderManager::RenderSlotTransitionReason::SUBMISSION_ACCEPTED) ==
        CRenderManager::RenderSlotTransitionResult::SUCCESS;

    const bool current =
        manager.TransitionSlot(frame, CRenderManager::RenderSlotState::RETIRING,
                               CRenderManager::RenderSlotState::PRESENT_CURRENT,
                               CRenderManager::RenderSlotTransitionReason::SELECT_DUE_FRAME) ==
        CRenderManager::RenderSlotTransitionResult::SUCCESS;

    const bool past =
        manager.TransitionSlot(
            frame, CRenderManager::RenderSlotState::RETIRING,
            CRenderManager::RenderSlotState::PRESENT_PAST,
            CRenderManager::RenderSlotTransitionReason::RETAIN_CURRENT_NEAR_DUE) ==
        CRenderManager::RenderSlotTransitionResult::SUCCESS;

    return queued || current || past;
  }

  static bool ReplaceModelCurrent(CRenderManager& manager,
                                  const CRenderManager::PresentationFrame& current,
                                  const CRenderManager::PresentationFrame& queued)
  {
    return manager.ReplaceCurrentWithQueued(
        current, queued, CRenderManager::RenderSlotTransitionReason::SELECT_DUE_FRAME);
  }

  static bool RetainModelCurrent(CRenderManager& manager,
                                 const CRenderManager::PresentationFrame& current,
                                 const CRenderManager::PresentationFrame& queued)
  {
    return manager.RetainCurrentAndPresentQueued(
        current, queued, CRenderManager::RenderSlotTransitionReason::RETAIN_CURRENT_NEAR_DUE);
  }

  static bool RetainModelSkipped(CRenderManager& manager,
                                 const CRenderManager::PresentationFrame& previousPast,
                                 const CRenderManager::PresentationFrame& skipped)
  {
    return manager.RetainSkippedQueuedFrame(
        previousPast, skipped,
        CRenderManager::RenderSlotTransitionReason::RETAIN_SKIPPED_LATE_FRAME);
  }

  static KODI::VIDEO::PresentationTargetIdentity Target()
  {
    const KODI::VIDEO::PresentationTargetOutputProjection projection{
        KODI::VIDEO::OutputSurfaceEncoding::SDR,
        KODI::VIDEO::OutputColorPrimaries::BT709,
        KODI::VIDEO::OutputColorTransfer::SDR,
        KODI::VIDEO::OutputColorRange::FULL,
        KODI::VIDEO::OutputEncoding::SDR_BT709};
    return *KODI::VIDEO::BuildPresentationTargetIdentity(
        KODI::WINDOWING::PresentationSurfaceIdentity{7},
        KODI::WINDOWING::PresentationDrawableGeneration{19}, projection,
        {KODI::VIDEO::PresentationTargetComponentModel::RGB,
         KODI::VIDEO::PresentationTargetPrecisionRequirement::UNKNOWN,
         KODI::VIDEO::PresentationTargetAlphaRequirement::UNKNOWN});
  }

  static KODI::VIDEO::PresentationTargetCoordinatorSnapshot
  PresentationTargetSnapshot(const CRenderManager& manager)
  {
    std::unique_lock lock(manager.m_presentlock);
    return manager.m_presentationTargetAuthority.Snapshot();
  }

  static KODI::VIDEO::PresentationTargetGeneration RetireTarget(
      CRenderManager& manager, const KODI::VIDEO::PresentationTargetIdentity& identity)
  {
    const auto generation = ActivateTarget(manager, identity);
    if (!generation.IsValid())
      return {};
    std::unique_lock lock(manager.m_presentlock);
    EXPECT_EQ(manager.m_presentationTargetAuthority.BeginRetirement(generation),
              KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED);
    return generation;
  }

  static KODI::VIDEO::PresentationTargetGeneration ActivateTarget(
      CRenderManager& manager, const KODI::VIDEO::PresentationTargetIdentity& identity)
  {
    std::unique_lock lock(manager.m_presentlock);
    const auto generation = manager.m_presentationTargetAuthority.BeginPreparing(identity);
    EXPECT_TRUE(generation);
    if (!generation)
      return {};
    const KODI::VIDEO::PresentationTargetActivationEvidence evidence{
        *generation, identity, KODI::VIDEO::PresentationTargetReadiness::READY,
        KODI::VIDEO::PresentationTargetReadiness::READY,
        KODI::VIDEO::PresentationTargetReadiness::READY};
    const auto snapshot = manager.m_presentationTargetAuthority.Snapshot();
    const auto ticket = manager.m_presentationTargetAuthority.PrepareActivation(
        evidence, snapshot.active ? std::optional{snapshot.active->generation} : std::nullopt);
    EXPECT_TRUE(ticket);
    if (!ticket)
      return {};
    EXPECT_EQ(manager.m_presentationTargetAuthority.CommitActivation(*ticket),
              KODI::VIDEO::PresentationTargetCoordinatorResult::ACCEPTED);
    return *generation;
  }

  static void AddTargetRealizationProvenance(
      CRenderManager& manager,
      const KODI::VIDEO::PresentationTargetRealizationParticipantIdentity& provenance)
  {
    manager.m_outputTransitionService.RecordPresentationTargetRealization(provenance);
  }

  static void AddDisplacedTargetTerminality(
      CRenderManager& manager,
      const KODI::VIDEO::PresentationTargetRealizationParticipantIdentity& terminality)
  {
    manager.m_outputTransitionService.RecordPresentationTargetRealizationTerminality(terminality);
  }

  static size_t TargetRealizationProvenanceCount(
      const CRenderManager& manager,
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity)
  {
    return manager.m_outputTransitionService
        .ObservePresentationTargetVideoRetirement(generation, identity)
        .realizations.size();
  }

  static size_t DisplacedTargetTerminalityCount(
      const CRenderManager& manager,
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity)
  {
    return manager.m_outputTransitionService
        .ObservePresentationTargetVideoRetirement(generation, identity)
        .terminalities.size();
  }

  static void ApplyPresentationTargetRetirementProgress(CRenderManager& manager)
  {
    manager.ApplyPresentationTargetRetirementProgress();
  }

  static void ReconcileLivePresentationTargetAfterRender(CRenderManager& manager)
  {
    manager.ReconcileLivePresentationTargetAfterRender(CRenderManager::PresentationFrame{});
  }


};

TEST(TestRenderManagerFlush, PreparedFlushRequiresExactNonzeroRendererGeneration)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsPreparedRendererExecutionCurrent(0, 0));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsPreparedRendererExecutionCurrent(1, 0));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsPreparedRendererExecutionCurrent(1, 2));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsPreparedRendererExecutionCurrent(7, 7));
}

KODI::VIDEO::PresentationTargetRealizationBinding TargetRealizationBinding(
    const KODI::VIDEO::PresentationTargetGeneration& generation,
    const KODI::VIDEO::PresentationTargetIdentity& identity)
{
  return {generation, identity,
          {{KODI::RENDERING::GraphicsBackendType::OPENGL,
            KODI::RENDERING::GraphicsPhysicalDeviceIdentity{7}, 13},
           29}};
}

KODI::VIDEO::PresentationTargetRealizationParticipantObservation TargetParticipant(
    const KODI::VIDEO::PresentationTargetRealizationBinding& binding,
    KODI::VIDEO::PresentationTargetRealizationLifecycle lifecycle,
    bool includeRetirement)
{
  KODI::VIDEO::PresentationTargetRealizationParticipantObservation participant;
  participant.participation =
      KODI::VIDEO::PresentationTargetRealizationParticipation::PARTICIPATING;
  participant.realization = {binding, lifecycle,
                             lifecycle == KODI::VIDEO::PresentationTargetRealizationLifecycle::READY};
  if (includeRetirement)
  {
    participant.retirement = {binding.targetGeneration, binding.targetIdentity,
                              {{binding, lifecycle, false}}};
  }
  return participant;
}

TEST(TestRenderManagerShutdownAdmission,
     VideoUnInitPreservesPlatformOwnedActivePresentationTarget)
{
  using namespace KODI::VIDEO;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  CScopedProcessThreadMessenger processThread;
  CWinSystemWaylandVulkan system;
  CScopedWinSystemRegistration winSystemRegistration{&system};
  auto& presentation = system.GetPresentationTargetAuthority();
  auto& transitionService = system.GetVideoOutputTransitionService();
  const auto* const canonicalCoordinator = &transitionService.Observer().Coordinator();
  const auto target = CTestRenderManagerFlushAccess::Target();
  const auto generation = presentation.BeginPreparing(target);
  ASSERT_TRUE(generation);
  const PresentationTargetActivationEvidence evidence{
      *generation, target, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto ticket = presentation.PrepareActivation(evidence, std::nullopt);
  ASSERT_TRUE(ticket);
  ASSERT_EQ(presentation.CommitActivation(*ticket), PresentationTargetCoordinatorResult::ACCEPTED);

  {
    CTestRenderMsg renderMsg;
    CDVDClock clock;
    CRenderManager manager(clock, &renderMsg, presentation,
                           system.GetVideoColorPolicyAuthority(),
                           system.GetVideoOutputPreparationAuthority(), transitionService);
    EXPECT_EQ(CTestRenderManagerFlushAccess::OutputCoordinator(manager), canonicalCoordinator);

    bool rendererDestroyed = false;
    auto* renderer = new CTestSubmissionRenderer(RendererSubmissionStatus::ACCEPTED,
                                                  RendererSubmissionCapacity::AVAILABLE);
    renderer->destructionObserver = [&] { rendererDestroyed = true; };
    ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, renderer));
    CTestRenderManagerFlushAccess::SetConfigured(manager, true);

    ASSERT_TRUE(CTestRenderManagerFlushAccess::UnInit(manager));
    EXPECT_TRUE(rendererDestroyed);
    EXPECT_FALSE(manager.IsConfigured());
  }

  EXPECT_EQ(&transitionService.Observer().Coordinator(), canonicalCoordinator);

  const auto afterStop = presentation.Snapshot();
  ASSERT_TRUE(afterStop.active);
  EXPECT_EQ(afterStop.active->generation, *generation);
  EXPECT_EQ(afterStop.active->identity, target);
  EXPECT_EQ(afterStop.active->lifecycle, PresentationTargetLifecycle::ACTIVE);
  EXPECT_EQ(afterStop.active->useAdmission, PresentationTargetUseAdmission::OPEN);
  EXPECT_FALSE(afterStop.preparing);
  EXPECT_FALSE(afterStop.retiring);

  // A later player borrows the same application-owned coordinator rather than
  // creating a per-player replacement.
  {
    CTestRenderMsg nextRenderMsg;
    CDVDClock nextClock;
    CRenderManager nextManager(nextClock, &nextRenderMsg, presentation,
                              system.GetVideoColorPolicyAuthority(),
                              system.GetVideoOutputPreparationAuthority(), transitionService);
    EXPECT_EQ(CTestRenderManagerFlushAccess::OutputCoordinator(nextManager),
              canonicalCoordinator);
  }
}

struct PresentationTargetRetirementTestContext
{
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  KODI::VIDEO::PresentationTargetAuthority presentationTargetAuthority;
  KODI::VIDEO::VideoColorPolicyAuthority colorPolicyAuthority;
  KODI::VIDEO::VideoOutputPreparationAuthority outputPreparationAuthority;
  CRenderManager manager{clock, &renderMsg, presentationTargetAuthority, colorPolicyAuthority,
                         outputPreparationAuthority};
};


TEST(TestRenderManagerFlush, ShutdownWithoutRendererPreservesApplicationColorPolicy)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  PresentationTargetAuthority presentation;
  VideoColorPolicyAuthority colorPolicy;
  VideoOutputPreparationAuthority outputPreparation;
  CRenderManager manager(clock, nullptr, presentation, colorPolicy, outputPreparation);

  // Model the application/window-system-owned GUI policy that remains after
  // the renderer participant has been terminally detached.
  VideoColorPolicySnapshots guiPolicy;
  guiPolicy.hasOutputEnvironment = true;
  guiPolicy.outputEnvironment.displayQuery.status =
      DisplayCapabilityQueryStatus::AVAILABLE;
  guiPolicy.outputEnvironment.rangeStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  guiPolicy.outputEnvironment.range = OutputColorRange::FULL;
  guiPolicy.outputEnvironment.guiReferenceWhiteStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  guiPolicy.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  guiPolicy.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::SYSTEM_POLICY;

  const auto published = colorPolicy.Publish(std::move(guiPolicy));
  ASSERT_TRUE(published.HasValidGenerations());
  ASSERT_TRUE(published.hasOutputEnvironment);
  ASSERT_TRUE(published.outputEnvironment.Identity().IsValid());

  const auto before = colorPolicy.GetPublished();
  ASSERT_TRUE(before);

  // A repeated CloseFile/flush after renderer teardown has no renderer
  // participant left to revoke. It may still reconcile other shutdown
  // authorities, but it must preserve the application-owned GUI policy.
  ASSERT_TRUE(manager.Flush(false, {RenderFlushReason::SHUTDOWN}));

  const auto after = colorPolicy.GetPublished();
  ASSERT_TRUE(after);
  EXPECT_TRUE(after->hasOutputEnvironment);
  EXPECT_TRUE(after->outputEnvironment.Identity().IsValid());

  EXPECT_EQ(after->renderer.generation, before->renderer.generation);
  EXPECT_EQ(after->display.generation, before->display.generation);
  EXPECT_EQ(after->settings.generation, before->settings.generation);
  EXPECT_EQ(after->outputEnvironment.Identity(),
            before->outputEnvironment.Identity());
}

KODI::VIDEO::VideoColorPolicyResult AuthoritativeOutputPolicy(
    CRenderManager& manager,
    KODI::VIDEO::OutputEncoding encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020,
    float guiReferenceWhiteNits = 203.0F);

struct IntegratedWaylandRuntimeHost final : KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost
{
  struct OutputResolutionObservation
  {
    bool hadPreparing{};
    std::optional<KODI::VIDEO::PresentationTargetInstance> preparing;
    std::optional<KODI::VIDEO::PresentationTargetInstance> active;
    std::optional<KODI::VIDEO::PresentationTargetInstance> retiring;
    std::optional<KODI::RENDERING::VULKAN::VulkanRuntimeBundle::OutputRealizationInput> resolved;
  };

  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& system;
  KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe recipe{
      KODI::RENDERING::VULKAN::TEST::GuiOnlyRecipe()};
  KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot current;
  CRenderManager* renderManager{};
  std::vector<std::unique_ptr<KODI::RENDERING::VULKAN::TEST::NativeGraphState>> states;
  std::vector<uint64_t> outputPublicationGenerations;
  std::vector<OutputResolutionObservation> outputResolutions;
  std::vector<KODI::RENDERING::VULKAN::VulkanRuntimeBundle*> attached;
  unsigned int buildCount{};
  int lastBuildStatus{-1};
  bool hostActivationAttempted{};
  bool hostActivationReturned{};
  bool hostCandidatePrepared{};
  bool hostCandidateIdentityValid{};
  bool hostCandidateMatchesPreparing{};
  bool hostCandidateMatchesActive{};
  bool hostHadRetiring{};
  std::optional<HostActivationTicket> lastHostTicket;
  bool hostCommitCalled{};
  bool runtimePublishedCalled{};
  bool outputActivationCommittedCalled{};
  bool hostActivationCancelled{};
  mutable bool hostTicketCurrentAtCheck{};
  KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController controller{*this};

  explicit IntegratedWaylandRuntimeHost(
      KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan& winsystem)
    : system{winsystem}
  {
  }

  static KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot Snapshot(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& recipe,
      uint64_t generation,
      uint32_t width,
      uint32_t height,
      double scale)
  {
    using namespace KODI;
    auto snapshot = RENDERING::VULKAN::TEST::GuiOnlySnapshot(recipe, generation);
    snapshot.geometry = {{static_cast<int>(width), static_cast<int>(height)},
                         {static_cast<int>(width), static_cast<int>(height)},
                         {static_cast<int>(width), static_cast<int>(height)}, scale,
                         WINDOWING::PresentationGeneration{generation},
                         WINDOWING::PresentationDrawableGeneration{generation}};
    snapshot.guiExtent = {width, height};
    return snapshot;
  }

  void UseLatestNativeState()
  {
    if (states.empty())
      return;
    auto& state = *states.back();
    // The fake Vulkan counter is the only completion source. Advancing it to the highest
    // submitted marker models native completion; no target or lifecycle state is synthesized.
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    KODI::RENDERING::VULKAN::TEST::g_nativeGraphState = &state;
    KODI::RENDERING::VULKAN::TEST::g_state = &state.draw;
  }

  std::optional<KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot> AcquireSnapshot() noexcept override
  {
    UseLatestNativeState();
    return current;
  }

  KODI::RENDERING::VULKAN::VulkanNativeRuntimeBuilderResult BuildCandidate(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& candidateRecipe,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor) noexcept override
  {
    using namespace KODI::RENDERING::VULKAN;
    ++buildCount;
    states.emplace_back(std::make_unique<TEST::NativeGraphState>());
    auto& state = *states.back();
    state.surfaceExtent = snapshot.guiExtent;
    state.draw.maxImageExtent = {snapshot.guiExtent.width, snapshot.guiExtent.height, 1};
    TEST::g_nativeGraphState = &state;
    TEST::g_state = &state.draw;
    const auto outputResolver = [this](VulkanRuntimeBundle& candidate,
                                       const VulkanNativeRuntimeSnapshot& fresh) {
      const auto before = system.GetPresentationTargetAuthority().Snapshot();
      const KODI::WINDOWING::WAYLAND::WaylandNativeSurfaceSnapshot native{
          fresh.display, fresh.surface, fresh.surfaceIdentity, fresh.geometry, std::nullopt, 0};
      auto resolved = KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess::
          BuildOutputRealizationInput(system, candidate, native);
      outputResolutions.push_back({before.preparing.has_value(), before.preparing, before.active,
                                   before.retiring, resolved});
      return resolved;
    };
    auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
        candidateRecipe, snapshot, outputResolver, TEST::NativeApis(), predecessor);
    lastBuildStatus = static_cast<int>(result.status);
    const auto publication = renderManager
                                 ? CTestRenderManagerFlushAccess::
                                       StoredRenderTargetPreparationPublication(*renderManager)
                                 : std::nullopt;
    outputPublicationGenerations.push_back(publication ? publication->publicationGeneration : 0);
    return result;
  }

  bool Attach(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    attached.push_back(&runtime);
    return true;
  }

  std::optional<HostActivationTicket> PrepareHostActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    hostCommitCalled = false;
    runtimePublishedCalled = false;
    outputActivationCommittedCalled = false;
    hostActivationCancelled = false;
    hostActivationAttempted = true;
    const auto snapshot = system.GetPresentationTargetAuthority().Snapshot();
    const auto& identity = runtime.OutputPresentationTargetIdentity();
    hostCandidatePrepared = runtime.IsPreparedForActivation();
    hostCandidateIdentityValid = identity.IsValid();
    hostCandidateMatchesPreparing =
        snapshot.preparing && snapshot.preparing->identity == identity;
    hostCandidateMatchesActive = snapshot.active && snapshot.active->identity == identity;
    hostHadRetiring = snapshot.retiring.has_value();
    const auto ticket = system.PrepareHostActivation(runtime);
    hostActivationReturned = ticket.has_value();
    lastHostTicket = ticket;
    if (ticket)
      hostTicketCurrentAtCheck = system.IsHostActivationCurrent(*ticket);
    return ticket;
  }

  bool RuntimeRequiredByPresentationAuthority(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    const auto snapshot = system.GetPresentationTargetAuthority().Snapshot();
    const auto owns = [&](const auto& target)
    {
      return target && controller.FindCommittedRuntimeForPresentationTarget(
                           target->generation, target->identity) == &runtime;
    };
    return owns(snapshot.active) || owns(snapshot.retiring);
  }

  void CommitHostActivation(HostActivationTicket ticket) noexcept override
  {
    hostCommitCalled = true;
    system.CommitHostActivation(ticket);
    if (ticket.IsValid())
      attached.push_back(ticket.candidate);
  }

  void CancelHostActivation(HostActivationTicket ticket) noexcept override
  {
    hostActivationCancelled = true;
    system.CancelHostActivation(ticket);
  }

  bool IsHostActivationCurrent(HostActivationTicket ticket) const noexcept override
  {
    hostTicketCurrentAtCheck = system.IsHostActivationCurrent(ticket);
    return hostTicketCurrentAtCheck;
  }

  void RuntimePublished(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    runtimePublishedCalled = true;
    system.RuntimePublished(runtime);
  }

  void OutputActivationCommitted(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
      const HostActivationTicket& ticket) noexcept override
  {
    outputActivationCommittedCalled = true;
    system.OutputActivationCommitted(predecessor, candidate, reservation, ticket);
  }

  bool Activate(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    return runtime.Activate();
  }

  bool Retire(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    return system.Retire(runtime);
  }

  bool RetireSupersededRuntime(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    return system.RetireSupersededRuntime(runtime);
  }

  void Detach(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    system.Detach(runtime);
    std::erase(attached, &runtime);
  }

  bool BeginBaseRender() noexcept override { return true; }

  KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress ProgressUntilSettled()
  {
    for (unsigned int attempt = 0; attempt < 32; ++attempt)
    {
      const auto progress = controller.Progress();
      if (progress != KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::WAITING)
        return progress;
    }
    return KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::WAITING;
  }
};

struct IntegratedOutputActivationHost final
  : KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost
{
  struct ShutdownOwnerBindingEvidence
  {
    KODI::VIDEO::OutputResourceKind kind;
    KODI::VIDEO::OutputOwnerBindingLifecycle lifecycle;
    uint64_t currentOwner;
    uint64_t runtimeOwner;
    uint64_t tokenGeneration;
  };

  CRenderManager& manager;
  KODI::VIDEO::PresentationTargetAuthority& presentation;
  KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe recipe{
      KODI::RENDERING::VULKAN::TEST::GuiOnlyRecipe()};
  KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot current;
  std::vector<std::unique_ptr<KODI::RENDERING::VULKAN::TEST::NativeGraphState>> states;
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* hostActive{};
  KODI::RENDERING::VULKAN::VulkanRuntimeBundle* stagedHost{};
  uint64_t hostTicketGeneration{};
  uint64_t nextHostTicket{1};
  bool sawSurfaceRetirementBeforeRelease{};
  bool sawTargetRetirementBeforeRelease{};
  std::vector<uint64_t> releasedSurfaceTokens;
  std::vector<uint64_t> releasedTargetTokens;
  std::vector<KODI::VIDEO::OutputOwnerRetirementStatus> surfaceCompletionStatuses;
  std::vector<KODI::VIDEO::OutputOwnerRetirementStatus> targetCompletionStatuses;
  bool observeShutdownGates{};
  mutable unsigned int shutdownFoundationGateQueries{};
  mutable bool shutdownLocalQuiescentAtGate{};
  mutable bool shutdownFoundationQuiescentAtGate{};
  unsigned int shutdownOwnerProgressCalls{};
  bool shutdownOwnerProgressSawQuiescent{};
  std::vector<ShutdownOwnerBindingEvidence> shutdownOwnerBindings;
  int lastBuildStatus{-1};
  KODI::RENDERING::VULKAN::VulkanRuntimeGenerationController controller{*this};

  IntegratedOutputActivationHost(CRenderManager& renderManager,
                                 KODI::VIDEO::PresentationTargetAuthority& targetAuthority)
    : manager{renderManager}, presentation{targetAuthority}
  {
  }

  // Match the real host's authoritative PTA observation. Without this override
  // the inherited empty snapshot makes geometry handoff qualification unreachable.
  [[nodiscard]] KODI::VIDEO::PresentationTargetCoordinatorSnapshot
  ObservePresentationTargets() const override
  {
    return presentation.Snapshot();
  }

  static KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot Snapshot(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& recipe,
      uint64_t generation,
      VkExtent2D extent = {64, 36})
  {
    using namespace KODI::RENDERING::VULKAN;
    auto snapshot = TEST::GuiOnlySnapshot(recipe, generation);
    snapshot.geometry = {{static_cast<int>(extent.width), static_cast<int>(extent.height)},
                         {static_cast<int>(extent.width), static_cast<int>(extent.height)},
                         {static_cast<int>(extent.width), static_cast<int>(extent.height)}, 1.0,
                         KODI::WINDOWING::PresentationGeneration{generation},
                         snapshot.drawableGeneration};
    snapshot.guiExtent = extent;
    return snapshot;
  }

  void AdvanceFakeCompletion()
  {
    if (states.empty())
      return;
    auto& state = *states.back();
    state.completedValue = std::max(state.completedValue, state.lastTimelineSignalValue);
    KODI::RENDERING::VULKAN::TEST::g_nativeGraphState = &state;
    KODI::RENDERING::VULKAN::TEST::g_state = &state.draw;
  }

  std::optional<KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot> AcquireSnapshot() noexcept override
  {
    AdvanceFakeCompletion();
    return current;
  }

  // Test-host capability. Enabled explicitly only for the final output-only
  // successor; previous phases retain their existing admission behaviour.
  bool enableExactOutputOnlyStage{false};

  bool CanPrepareSuccessorWhileActive(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& active,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& desired,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot) noexcept override
  {
    const auto targets = presentation.Snapshot();

    const bool qualified =
        enableExactOutputOnlyStage &&
        active.IsActive() &&
        targets.active.has_value() &&
        !targets.preparing &&
        !targets.retiring &&
        desired.outputTransitionCorrelation.has_value() &&
        active.OutputPresentationTargetGeneration() ==
            targets.active->generation.value &&
        active.OutputPresentationTargetIdentity() ==
            targets.active->identity &&
        snapshot.surfaceIdentity == targets.active->identity.surface &&
        snapshot.drawableGeneration == targets.active->identity.drawable;

    if (enableExactOutputOnlyStage)
      GTEST_LOG_(INFO)
          << "B1h_GEN4_HOST_STAGE qualified=" << qualified
          << " activeRuntime=" << active.Generation()
          << " activePta="
          << (targets.active ? targets.active->generation.value : 0)
          << " preparing=" << targets.preparing.has_value()
          << " retiring=" << targets.retiring.has_value()
          << " exactDrawable="
          << (targets.active &&
              snapshot.drawableGeneration == targets.active->identity.drawable);

    return qualified;
  }

  KODI::RENDERING::VULKAN::VulkanNativeRuntimeBuilderResult BuildCandidate(
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeRecipe& candidateRecipe,
      const KODI::RENDERING::VULKAN::VulkanNativeRuntimeSnapshot& snapshot,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor) noexcept override
  {
    using namespace KODI::RENDERING::VULKAN;
    states.emplace_back(std::make_unique<TEST::NativeGraphState>());
    auto& state = *states.back();
    state.enableSwapchainMaintenance1 = true;
    state.surfaceExtent = snapshot.guiExtent;
    state.draw.maxImageExtent = {snapshot.guiExtent.width, snapshot.guiExtent.height, 1};
    TEST::g_nativeGraphState = &state;
    TEST::g_state = &state.draw;
    const auto guiOnlyOutputResolver =
        [](VulkanRuntimeBundle& bundle, const VulkanNativeRuntimeSnapshot& fresh)
        -> std::optional<VulkanRuntimeBundle::OutputRealizationInput>
    {
      auto resolved = TEST::GuiOnlyOutputResolver()(bundle, fresh);
      if (!resolved || !resolved->contract)
        return std::nullopt;
      const auto& contract = *resolved->contract;
      const KODI::VIDEO::PresentationTargetOutputProjection projection{
          contract.surfaceEncoding, contract.primaries, contract.transfer, contract.range,
          contract.encoding};
      if (!projection.IsValid())
        return std::nullopt;
      const auto requirements =
          KODI::VIDEO::BuildPresentationTargetFormatAlphaRequirements(projection);
      const auto identity = requirements
                                ? KODI::VIDEO::BuildPresentationTargetIdentity(
                                      fresh.surfaceIdentity, fresh.drawableGeneration, projection,
                                      *requirements)
                                : std::nullopt;
      if (!identity)
        return std::nullopt;
      resolved->presentationTargetIdentity = *identity;
      return resolved;
    };
    auto result = VulkanNativeRuntimeBuilder::CreateFromRecipe(
        candidateRecipe, snapshot, guiOnlyOutputResolver, TEST::NativeApis(), predecessor);
    lastBuildStatus = static_cast<int>(result.status);
    return result;
  }

  KODI::RENDERING::VULKAN::CandidatePublicationReadiness PrepareCandidatePublication(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    using namespace KODI::VIDEO;
    const auto& correlation = runtime.OutputTransitionProvenance();
    if (!correlation)
      return KODI::RENDERING::VULKAN::CandidatePublicationReadiness::READY;
    if (!runtime.OutputGraph() || !runtime.WaylandTarget() ||
        runtime.OutputGraph()->Targets().TargetCount() == 0 ||
        !runtime.WaylandTarget()->IsCoreReady() ||
        !runtime.WaylandTarget()->SurfaceFacts().IsValid() ||
        !runtime.IsPreparedForActivation())
      return KODI::RENDERING::VULKAN::CandidatePublicationReadiness::FAILED;
    const auto status = manager.RegisterVulkanRuntimeOutputOwnersCandidate(
        *correlation, runtime.OwnerInstanceIdentity());
    if (status == OutputOwnerBindingStatus::BOUND ||
        status == OutputOwnerBindingStatus::DUPLICATE ||
        status == OutputOwnerBindingStatus::NOT_REQUIRED)
      return KODI::RENDERING::VULKAN::CandidatePublicationReadiness::READY;
    if (status == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE ||
        status == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET)
      return KODI::RENDERING::VULKAN::CandidatePublicationReadiness::WAITING;
    return KODI::RENDERING::VULKAN::CandidatePublicationReadiness::FAILED;
  }

  void CancelCandidatePublication(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    if (runtime.OutputTransitionProvenance())
      static_cast<void>(manager.CancelVulkanRuntimeOutputOwnersCandidate(
          *runtime.OutputTransitionProvenance(), runtime.OwnerInstanceIdentity()));
  }

  bool Attach(KODI::RENDERING::VULKAN::VulkanRuntimeBundle&) noexcept override { return true; }

  std::optional<HostActivationTicket> PrepareHostActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    if (stagedHost || nextHostTicket == 0 || !runtime.PrepareActivation())
      return std::nullopt;
    const auto snapshot = presentation.Snapshot();
    const auto& identity = runtime.OutputPresentationTargetIdentity();
    const auto target = snapshot.preparing && snapshot.preparing->identity == identity
                            ? snapshot.preparing
                            : (snapshot.active && snapshot.active->identity == identity
                                   ? snapshot.active
                                   : std::nullopt);
    if (!target)
      return std::nullopt;
    const bool reaffirm = snapshot.active &&
                          snapshot.active->generation == target->generation &&
                          !snapshot.preparing;
    const KODI::VIDEO::PresentationTargetActivationEvidence evidence{
        target->generation, target->identity, KODI::VIDEO::PresentationTargetReadiness::READY,
        KODI::VIDEO::PresentationTargetReadiness::READY,
        KODI::VIDEO::PresentationTargetReadiness::READY};
    const auto presentationTicket = presentation.PrepareActivation(
        evidence, reaffirm ? std::optional{target->generation}
                           : (snapshot.active
                                  ? std::optional{snapshot.active->generation}
                                  : std::nullopt));
    if (!presentationTicket)
      return std::nullopt;
    hostTicketGeneration = nextHostTicket++;
    stagedHost = &runtime;
    return HostActivationTicket{hostTicketGeneration, &runtime, presentationTicket};
  }

  bool RuntimeRequiredByPresentationAuthority(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    const auto snapshot = presentation.Snapshot();
    const auto owns = [&](const auto& target)
    {
      return target && controller.FindCommittedRuntimeForPresentationTarget(
                           target->generation, target->identity) == &runtime;
    };
    return owns(snapshot.active) || owns(snapshot.retiring);
  }

  void CommitHostActivation(HostActivationTicket ticket) noexcept override
  {
    if (!IsHostActivationCurrent(ticket))
      return;
    ticket.candidate->CommitPreparedActivation();
    hostActive = ticket.candidate;
    stagedHost = nullptr;
  }

  void CancelHostActivation(HostActivationTicket ticket) noexcept override
  {
    if (IsHostActivationCurrent(ticket))
    {
      ticket.candidate->CancelPreparedActivation();
      if (ticket.presentation)
        static_cast<void>(presentation.CancelActivation(*ticket.presentation));
      stagedHost = nullptr;
    }
  }

  bool IsHostActivationCurrent(HostActivationTicket ticket) const noexcept override
  {
    return ticket.IsValid() && ticket.value == hostTicketGeneration &&
           ticket.candidate == stagedHost && ticket.presentation &&
           presentation.IsActivationTicketCurrent(*ticket.presentation);
  }

  OutputActivationPreparation PrepareOutputActivation(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& candidate,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle* predecessor,
      OutputActivationPreparationTicket& preparation,
      KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept override
  {
    using namespace KODI::VIDEO;
    reservation = {};
    const auto& correlation = candidate.OutputTransitionProvenance();
    if (!correlation || !correlation->IsValid())
      return OutputActivationPreparation::FAILED;
    if (!preparation.IsValid())
      preparation.correlation = *correlation;
    if (preparation.correlation != *correlation)
      return OutputActivationPreparation::FAILED;
    if (!preparation.deferralBegun)
    {
      const auto deferral = manager.BeginVulkanOutputActivationDeferral(*correlation);
      if (deferral == CRenderManager::VulkanOutputActivationDeferralResult::STALE_CORRELATION)
        return OutputActivationPreparation::FAILED;
      if (deferral ==
          CRenderManager::VulkanOutputActivationDeferralResult::WAITING_FOR_PENDING_READY)
        return OutputActivationPreparation::WAITING;
      preparation.deferralBegun = true;
    }

    if (!preparation.physicalActivationPlan.IsValid())
    {
      PhysicalActivationPlanContext context;
      context.candidateRuntime = PhysicalActivationRuntimeIdentity{
          candidate.OwnerInstanceIdentity(), candidate.Generation()};
      if (predecessor)
        context.predecessorRuntime = PhysicalActivationRuntimeIdentity{
            predecessor->OwnerInstanceIdentity(), predecessor->Generation()};
      const auto planned = manager.PrepareVulkanPhysicalActivationPlan(
          *correlation, preparation.physicalActivationPlan, context);
      if (planned.code != OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED)
        return OutputActivationPreparation::FAILED;
    }
    if (preparation.physicalActivationPlan.correlation != *correlation ||
        preparation.physicalActivationPlan.candidateRuntimeIdentity !=
            std::optional<PhysicalActivationRuntimeIdentity>{PhysicalActivationRuntimeIdentity{
                candidate.OwnerInstanceIdentity(), candidate.Generation()}} ||
        preparation.physicalActivationPlan.predecessorRuntimeIdentity.has_value() !=
            (predecessor != nullptr) ||
        (predecessor &&
         preparation.physicalActivationPlan.predecessorRuntimeIdentity !=
             std::optional<PhysicalActivationRuntimeIdentity>{PhysicalActivationRuntimeIdentity{
                 predecessor->OwnerInstanceIdentity(), predecessor->Generation()}}))
      return OutputActivationPreparation::FAILED;

    if (preparation.physicalActivationPlan.destructiveActivationRequired)
    {
      preparation.destructiveAttemptBegun = true;
      if (!preparation.activationAttemptGeneration)
      {
        preparation.activationAttemptGeneration =
            manager.VulkanDestructiveActivationAttempt(*correlation);
        if (!preparation.activationAttemptGeneration)
        {
          const auto begun = manager.BeginVulkanDestructiveActivation(
              preparation.physicalActivationPlan);
          if (begun.code != OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED ||
              !begun.activationAttemptGeneration)
            return OutputActivationPreparation::FAILED;
          preparation.activationAttemptGeneration = begun.activationAttemptGeneration;
        }
      }
      if (!preparation.previousSurfaceDestroyed &&
          !manager.VulkanPreviousSurfaceDestroyed(*correlation))
      {
        PreviousSurfaceDisposition disposition{PreviousSurfaceDisposition::NOT_PRESENT};
        if (predecessor)
        {
          auto* previous = predecessor->WaylandTarget();
          if (!predecessor->IsQuiescent() || !previous || !previous->Target().IsReady() ||
              !previous->DestroyForDestructiveActivation())
            return OutputActivationPreparation::WAITING;
          preparation.previousSurfaceDestructionPerformed = true;
          disposition = PreviousSurfaceDisposition::DESTROYED;
        }
        const auto recorded = manager.RecordVulkanPreviousSurfaceDisposition(
            preparation.physicalActivationPlan, *preparation.activationAttemptGeneration,
            disposition);
        if (recorded.code != OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED)
        {
          return OutputActivationPreparation::FAILED;
        }
        preparation.previousSurfaceDestroyed = true;
      }
      preparation.candidateSurfaceToken = manager.PreparedVulkanSurfaceOwnerToken(*correlation);
      if (!preparation.candidateSurfaceToken)
        return OutputActivationPreparation::WAITING;
    }

    const auto status = manager.PrepareVulkanOutputActivation(
        preparation.physicalActivationPlan, preparation.candidateSurfaceToken,
        preparation.activationAttemptGeneration, reservation);
    if (status == OutputOwnerBindingStatus::BOUND)
      return reservation.IsValid() &&
                     reservation.physicalPlan == preparation.physicalActivationPlan
                 ? OutputActivationPreparation::READY
                 : OutputActivationPreparation::FAILED;
    if (status == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE ||
        status == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET)
      return OutputActivationPreparation::WAITING;
    return OutputActivationPreparation::FAILED;
  }

  KODI::VIDEO::OutputActivationCommitGateResult CommitOutputActivation(
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
      KODI::VIDEO::OutputActivationCommitFunction commitHostAndRuntime,
      void* commitContext) noexcept override
  {
    return manager.CommitVulkanOutputActivation(reservation, commitHostAndRuntime, commitContext);
  }

  void CancelOutputActivationTransaction(
      const OutputActivationPreparationTicket& preparation,
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation) noexcept override
  {
    if (preparation.IsValid())
      manager.CancelVulkanOutputActivationReservation(preparation.correlation, reservation);
    if (preparation.destructiveAttemptBegun && preparation.activationAttemptGeneration &&
        !preparation.previousSurfaceDestroyed &&
        !preparation.previousSurfaceDestructionPerformed)
      static_cast<void>(manager.AbortVulkanDestructiveActivationBeforeDisposition(
          preparation.correlation, *preparation.activationAttemptGeneration));
    if (preparation.previousSurfaceDestructionPerformed &&
        !preparation.previousSurfaceDestroyed && preparation.activationAttemptGeneration)
      static_cast<void>(manager.RecordVulkanPreviousSurfaceDisposition(
          preparation.physicalActivationPlan, *preparation.activationAttemptGeneration,
          KODI::VIDEO::PreviousSurfaceDisposition::DESTROYED));
  }

  void FinishOutputActivationCancellation(
      const OutputActivationPreparationTicket& preparation) noexcept override
  {
    if (preparation.IsValid() && preparation.deferralBegun)
      static_cast<void>(manager.EndVulkanOutputActivationDeferral(preparation.correlation));
  }

  void OutputActivationCommitted(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle*,
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle&,
      const KODI::VIDEO::OutputCoordinatorActivationReservation& reservation,
      const KODI::RENDERING::VULKAN::VulkanRuntimeGenerationHost::HostActivationTicket& ticket) noexcept override
  {
    if (ticket.presentation)
      static_cast<void>(presentation.CommitActivation(*ticket.presentation));
    if (reservation.IsValid())
      static_cast<void>(manager.EndVulkanOutputActivationDeferral(reservation.correlation));
  }

  bool RetiredRuntimeResourcesTerminal(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept override
  {
    const auto ownerIdentity = runtime.ActiveOutputOwnerIdentity();
    const auto& correlation = runtime.OutputTransitionProvenance();
    if (!ownerIdentity.IsValid() && !correlation)
      return true;
    const auto bindings = ownerIdentity.IsValid()
                              ? manager.GetVulkanOutputOwnerBindings(ownerIdentity)
                              : manager.GetVulkanOutputOwnerBindings(*correlation);
    return !bindings.empty() &&
           std::all_of(
               bindings.begin(), bindings.end(), [](const auto& binding)
               { return binding.lifecycle == KODI::VIDEO::OutputOwnerBindingLifecycle::TERMINAL; });
  }

  bool HasFinalShutdownAuthority(
      const KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) const noexcept override
  {
    if (observeShutdownGates)
    {
      ++shutdownFoundationGateQueries;
      shutdownLocalQuiescentAtGate = runtime.IsLocallyQuiescent();
      shutdownFoundationQuiescentAtGate = runtime.IsSharedFoundationQuiescent();
    }
    return false;
  }

  bool ProgressRetiredRuntimeResources(
      KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    using namespace KODI::VIDEO;
    if (observeShutdownGates)
    {
      ++shutdownOwnerProgressCalls;
      shutdownOwnerProgressSawQuiescent = runtime.IsQuiescent();
    }
    const auto ownerIdentity = runtime.ActiveOutputOwnerIdentity();
    const auto& correlation = runtime.OutputTransitionProvenance();
    if (!ownerIdentity.IsValid() && !correlation)
      return true;
    if (!runtime.IsQuiescent())
    {
      GTEST_LOG_(INFO) << "B1h_OWNER_RESOURCES_WAIT runtimeGeneration="
                       << runtime.Generation()
                       << " locallyQuiescent=" << runtime.IsLocallyQuiescent()
                       << " sharedFoundationQuiescent="
                       << runtime.IsSharedFoundationQuiescent();
      return false;
    }
    const auto bindings = ownerIdentity.IsValid()
                              ? manager.GetVulkanOutputOwnerBindings(ownerIdentity)
                              : manager.GetVulkanOutputOwnerBindings(*correlation);
    if (observeShutdownGates)
    {
      for (const auto& binding : bindings)
        shutdownOwnerBindings.push_back(
            {binding.kind, binding.lifecycle, binding.currentOwner.value,
             binding.ownerInstanceIdentity ? binding.ownerInstanceIdentity->value : 0,
             binding.requirement.token ? binding.requirement.token->generation : 0});
    }
    for (const auto& binding : bindings)
    {
      if (binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL)
        continue;
      if ((binding.kind != OutputResourceKind::SURFACE &&
           binding.kind != OutputResourceKind::RUNTIME_OUTPUT_TARGET) ||
          binding.lifecycle != OutputOwnerBindingLifecycle::RETIRING ||
          (ownerIdentity.IsValid() && binding.currentOwner != ownerIdentity) ||
          binding.ownerInstanceIdentity != runtime.OwnerInstanceIdentity() ||
          !binding.requirement.HasToken())
        return false;
      const auto retiring = CTestRenderManagerFlushAccess::ShadowRetiringOutputs(manager);
      const auto exactRecord = std::find_if(
          retiring.begin(), retiring.end(),
          [&binding, &ownerIdentity](const auto& record)
          {
            if (ownerIdentity.IsValid() && record.ownerIdentity != ownerIdentity)
              return false;
            return binding.kind == KODI::VIDEO::OutputResourceKind::SURFACE
                       ? record.surface.token == binding.requirement.token
                       : record.runtimeOutputTarget.token == binding.requirement.token;
          });
      if (exactRecord == retiring.end())
        return false;
      if (binding.kind == OutputResourceKind::SURFACE)
      {
        sawSurfaceRetirementBeforeRelease = true;
        auto* wayland = runtime.WaylandTarget();
        if (!wayland || (wayland->Target().IsReady() &&
                         !wayland->Target().CanDestroyForDestructiveActivation()) ||
            !runtime.ReleaseRetiredWaylandTarget())
          return false;
        releasedSurfaceTokens.push_back(binding.requirement.token->generation);
      }
      else
      {
        sawTargetRetirementBeforeRelease = true;
        if (!runtime.ReleaseRetiredOutputTarget())
          return false;
        releasedTargetTokens.push_back(binding.requirement.token->generation);
      }
      const auto completion = ownerIdentity.IsValid()
                                  ? manager.CompleteVulkanOutputOwnerResourceRetirement(
                                        ownerIdentity, binding.kind, *binding.requirement.token,
                                        OutputResourceCompletion::TERMINAL_SUCCESS)
                                  : manager.CompleteVulkanOutputOwnerResourceRetirement(
                                        *correlation, binding.kind, *binding.requirement.token,
                                        OutputResourceCompletion::TERMINAL_SUCCESS);
      if (binding.kind == OutputResourceKind::SURFACE)
        surfaceCompletionStatuses.push_back(completion.status);
      else
        targetCompletionStatuses.push_back(completion.status);
      if (completion.status != OutputOwnerRetirementStatus::COMPLETE &&
          completion.status != OutputOwnerRetirementStatus::UPDATED)
        return false;
    }
    return RetiredRuntimeResourcesTerminal(runtime);
  }

  bool Activate(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    return runtime.Activate();
  }

  bool Retire(KODI::RENDERING::VULKAN::VulkanRuntimeBundle& runtime) noexcept override
  {
    const auto ownership = runtime.ObserveOutstandingOwnership();
    GTEST_LOG_(INFO) << "B1h_RETIRE_ATTEMPT runtimeGeneration=" << runtime.Generation()
                     << " locallyQuiescent=" << runtime.IsLocallyQuiescent()
                     << " gui=" << ownership.gui
                     << " composition=" << ownership.composition
                     << " output=" << ownership.output
                     << " presentation=" << ownership.presentation
                     << " video=" << ownership.video
                     << " nativePresentation=" << runtime.HasOutstandingPresentationOwnership();
    if (auto* wayland = runtime.WaylandTarget();
        wayland && wayland->Target().IsReady() &&
        !wayland->Target().CanDestroyForDestructiveActivation())
      return false;
    const bool retired = runtime.BeginRetire() && runtime.FinishRetire();
    if (retired && hostActive == &runtime)
      hostActive = nullptr;
    return retired;
  }

  void Detach(KODI::RENDERING::VULKAN::VulkanRuntimeBundle&) noexcept override {}
  bool BeginBaseRender() noexcept override { return true; }

  KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress ProgressUntilSettled()
  {
    for (unsigned int attempt = 0; attempt < 32; ++attempt)
    {
      const auto progress = controller.Progress();
      if (progress != KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::WAITING)
        return progress;
    }
    return KODI::RENDERING::VULKAN::VulkanRuntimeGenerationProgress::WAITING;
  }
};

TEST(TestRenderManagerIntegratedOutputActivation,
     B1hKnownQueuedReleaseAllowsOnlySuccessorHandoffCertificate)
{
  using namespace KODI::RENDERING::VULKAN;
  VulkanRuntimeLocalQuiescenceCertificate certificate;
  certificate.graphOwnership.presentation = true;
  certificate.deferredNativePresentRelease = true;
  EXPECT_FALSE(certificate.IsComplete());
  EXPECT_TRUE(certificate.IsCompleteForSuccessorHandoff());
  certificate.graphOwnership.output = true;
  EXPECT_FALSE(certificate.IsCompleteForSuccessorHandoff());
  certificate.graphOwnership.output = false;
  certificate.deferredNativePresentRelease = false;
  EXPECT_FALSE(certificate.IsCompleteForSuccessorHandoff());
}

TEST(TestRenderManagerIntegratedOutputActivation,
     B1hNativePresentQualificationRejectsUnprovenRecords)
{
  using namespace KODI::RENDERING::VULKAN;
  constexpr uint64_t generation = 29;
  VulkanWaylandFrameRecord record{};
  record.swapchainGeneration = generation;
  record.state = VulkanWaylandImageState::PRESENT_QUEUED;
  record.presentEnqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  record.presentOperation.emplace();
  record.presentOperation->releaseFenceRequired = true;
  EXPECT_TRUE(VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(record, generation));
  EXPECT_FALSE(VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(record, generation + 1));

  record.state = VulkanWaylandImageState::ACQUIRED;
  EXPECT_FALSE(VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(record, generation));
  record.state = VulkanWaylandImageState::SUBMITTED;
  EXPECT_FALSE(VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(record, generation));
  record.state = VulkanWaylandImageState::PRESENT_ENQUEUE_UNKNOWN;
  EXPECT_FALSE(VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(record, generation));
  record.state = VulkanWaylandImageState::PRESENT_QUEUED;
  record.presentEnqueue = VulkanWaylandPresentEnqueueDisposition::UNKNOWN;
  EXPECT_FALSE(VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(record, generation));
  record.presentEnqueue = VulkanWaylandPresentEnqueueDisposition::ENQUEUED;
  record.presentOperation->releaseFenceRequired = false;
  EXPECT_FALSE(VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(record, generation));
  record.presentOperation.reset();
  EXPECT_FALSE(VulkanWaylandFrameLifecycle::IsKnownQueuedPresentRelease(record, generation));
}

TEST(TestRenderManagerIntegratedOutputActivation,
     GoldenLifecycleKeepsPhysicalOwnerIndependentFromCurrentExecutionRuntime)
{
  using namespace KODI::VIDEO;
  using namespace KODI::RENDERING::VULKAN;

  CDVDClock clock;
  CTestRenderMsg renderMsg;
  PresentationTargetAuthority presentation;
  VideoColorPolicyAuthority colorPolicy;
  VideoOutputPreparationAuthority outputPreparation;
  CRenderManager manager(clock, &renderMsg, presentation, colorPolicy, outputPreparation);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);
  struct IntegratedRendererReset
  {
    CRenderManager& manager;
    ~IntegratedRendererReset()
    {
      static_cast<void>(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
    }
  } rendererReset{manager};

  auto target1 = CTestRenderManagerFlushAccess::Target();
  target1 = KODI::RENDERING::VULKAN::TEST::PresentationIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{7},
      KODI::WINDOWING::PresentationDrawableGeneration{1});
  target1.formatAlpha.alpha = PresentationTargetAlphaRequirement::UNKNOWN;
  auto target2 = KODI::RENDERING::VULKAN::TEST::PresentationIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{7},
      KODI::WINDOWING::PresentationDrawableGeneration{2});
  target2.formatAlpha.alpha = PresentationTargetAlphaRequirement::UNKNOWN;
  auto target3 = KODI::RENDERING::VULKAN::TEST::PresentationIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{7},
      KODI::WINDOWING::PresentationDrawableGeneration{3});
  target3.formatAlpha.alpha = PresentationTargetAlphaRequirement::UNKNOWN;
  ASSERT_EQ(presentation.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, target1}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(presentation.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, target2}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto presentationState = presentation.Snapshot();
  ASSERT_TRUE(presentationState.preparing && presentationState.terminal);
  EXPECT_FALSE(presentationState.active);
  EXPECT_FALSE(presentationState.retiring);
  EXPECT_EQ(presentationState.preparing->identity, target2);
  EXPECT_EQ(presentationState.terminal->identity, target1);

  IntegratedOutputActivationHost host{manager, presentation};
  ASSERT_TRUE(host.controller.SetRecipe(host.recipe));
  host.current = IntegratedOutputActivationHost::Snapshot(host.recipe, 2);
  host.current.surfaceIdentity = target2.surface;
  const auto initialProgress = host.ProgressUntilSettled();
  ASSERT_EQ(initialProgress, VulkanRuntimeGenerationProgress::CURRENT)
      << "buildStatus=" << host.lastBuildStatus
      << " controllerState=" << static_cast<int>(host.controller.CurrentState())
      << " active=" << (host.controller.CurrentExecutionRuntime() != nullptr);
  auto* runtime2 = host.controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime2, nullptr);
  ASSERT_TRUE(runtime2->WaylandTarget());
  ASSERT_TRUE(runtime2->WaylandTarget()->Target().IsReady());
  ASSERT_EQ(runtime2->OutputPresentationTargetIdentity(), target2);
  EXPECT_EQ(runtime2->WaylandTarget()->Target().Identity().presentationGeneration, 2U);

  // A successor observation is independent from the now physically active target 2.
  ASSERT_EQ(presentation.ReconcileCandidate(
                {PresentationTargetCandidateAvailability::AVAILABLE, target3}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  presentationState = presentation.Snapshot();
  ASSERT_TRUE(presentationState.preparing && presentationState.active);
  EXPECT_FALSE(presentationState.retiring);
  EXPECT_EQ(presentationState.preparing->identity, target3);
  EXPECT_EQ(presentationState.active->identity, target2);
  target3 = presentationState.preparing->identity;

  // Keep target 2's exact accepted WSI present operation outstanding while the committed runtime
  // advances to target 3. This models a real queue-present ownership interval; the present fence
  // is deliberately unsignaled until after the exact predecessor retirement point below.
  KODI::RENDERING::VULKAN::VulkanWaylandAcquiredImage target2Acquired;
  ASSERT_EQ(host.states[0]->presentFenceStatus, VK_SUCCESS);
  ASSERT_EQ(runtime2->WaylandTarget()->Target().Lifecycle()->Acquire(
                *runtime2->WaylandTarget()->Target().Swapchain(), 0, 0, target2Acquired),
            KODI::RENDERING::VULKAN::VulkanWaylandFrameStatus::SUCCESS);
  KODI::RENDERING::VULKAN::VulkanCompletionToken target2Completion;
  target2Completion.executionContext = runtime2->Foundation()->Device().ExecutionContext();
  target2Completion.queue = {runtime2->Foundation()->Device().PresentFamily(), 0};
  target2Completion.semaphore = runtime2->Foundation()->Completion().Semaphore();
  target2Completion.timelineValue = 1;
  target2Completion.presentationGeneration =
      runtime2->WaylandTarget()->Target().Swapchain()->Generation();
  ASSERT_EQ(runtime2->WaylandTarget()->Target().Lifecycle()->MarkSubmitted(target2Acquired,
                                                                           target2Completion),
            KODI::RENDERING::VULKAN::VulkanWaylandFrameStatus::SUCCESS);
  KODI::RENDERING::VULKAN::VulkanWaylandPresentOperation target2PresentOperation{};
  ASSERT_EQ(runtime2->WaylandTarget()->Target().Lifecycle()->Present(
                *runtime2->WaylandTarget()->Target().Swapchain(),
                runtime2->Foundation()->Device().QueueAuthority(), target2Completion.queue,
                target2Acquired, target2PresentOperation),
            KODI::RENDERING::VULKAN::VulkanWaylandFrameStatus::SUCCESS);
  ASSERT_TRUE(target2PresentOperation.releaseFenceRequired);
  host.states[0]->presentFenceStatus = VK_NOT_READY;
  EXPECT_FALSE(runtime2->WaylandTarget()->Target().CanDestroy());
  EXPECT_FALSE(runtime2->WaylandTarget()->Target().CanDestroyForDestructiveActivation());

  host.current = IntegratedOutputActivationHost::Snapshot(host.recipe, 3);
  host.current.surfaceIdentity = target3.surface;
  const auto successorProgress = host.ProgressUntilSettled();
  const auto presentationCommitResult =
      KODI::RENDERING::VULKAN::TEST::
          VulkanRuntimeGenerationControllerTestAccess::PresentationCommitResult(host.controller);
  ASSERT_EQ(successorProgress, VulkanRuntimeGenerationProgress::CURRENT)
      << "presentationCommitAttempted=" << presentationCommitResult.has_value()
      << " presentationCommitStatus="
      << (presentationCommitResult ? static_cast<int>(presentationCommitResult->status) : -1)
      << " waylandStatus="
      << (presentationCommitResult
              ? static_cast<int>(presentationCommitResult->waylandTargetStatus)
              : -1);
  auto* runtime3 = host.controller.CurrentExecutionRuntime();
  ASSERT_NE(runtime3, nullptr);
  ASSERT_TRUE(runtime3->WaylandTarget());
  EXPECT_EQ(runtime3->WaylandTarget()->Target().Identity().presentationGeneration, 3U);
  EXPECT_EQ(presentation.Snapshot().active->generation.value, 3U);
  EXPECT_FALSE(presentation.Snapshot().preparing);
  EXPECT_EQ(presentation.Snapshot().retiring->generation.value, 2U);
  const auto activePresentation3 = presentation.Snapshot().active;
  ASSERT_TRUE(activePresentation3);
  auto* presentationRuntime3 = host.controller.FindCommittedRuntimeForPresentationTarget(
      activePresentation3->generation, activePresentation3->identity);
  ASSERT_NE(presentationRuntime3, nullptr);
  EXPECT_EQ(presentationRuntime3, runtime3);
  EXPECT_EQ(presentationRuntime3, host.controller.CurrentExecutionRuntime());
  EXPECT_EQ(presentationRuntime3->OutputPresentationTargetIdentity(), target3);
  const auto retiredPresentation2 = presentation.Snapshot().retiring;
  ASSERT_TRUE(retiredPresentation2);
  auto* presentationRuntime2 = host.controller.FindCommittedRuntimeForPresentationTarget(
      retiredPresentation2->generation, retiredPresentation2->identity);
  ASSERT_NE(presentationRuntime2, nullptr);
  EXPECT_EQ(presentationRuntime2, runtime2);
  auto mismatchedActiveIdentity = activePresentation3->identity;
  mismatchedActiveIdentity.drawable = KODI::WINDOWING::PresentationDrawableGeneration{99};
  EXPECT_EQ(host.controller.FindCommittedRuntimeForPresentationTarget(
                activePresentation3->generation, mismatchedActiveIdentity),
            nullptr)
      << "no exact committed owner means WAIT; another runtime must not substitute";
  EXPECT_EQ(host.controller.CurrentExecutionRuntime(), runtime3);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));

  auto* baselineRuntime = host.controller.FindCommittedRuntimeForPresentationTarget(
      activePresentation3->generation, activePresentation3->identity);
  ASSERT_NE(baselineRuntime, nullptr);
  EXPECT_EQ(baselineRuntime, runtime3);
  const auto& baselineNativeIdentity = baselineRuntime->WaylandTarget()->Target().Identity();
  EXPECT_EQ(baselineNativeIdentity.surface, presentation.Snapshot().active->identity.surface);
  EXPECT_EQ(baselineNativeIdentity.drawable, activePresentation3->identity.drawable);
  EXPECT_EQ(baselineNativeIdentity.presentationGeneration,
            activePresentation3->generation.value);
  EXPECT_TRUE(baselineNativeIdentity.executionContext.IsValid());
  EXPECT_NE(baselineNativeIdentity.swapchainGeneration, 0U);
  EXPECT_EQ(baselineRuntime->OutputPresentationTargetIdentity(),
            activePresentation3->identity);
  EXPECT_EQ(runtime3->WaylandTarget()->Target().Identity().presentationGeneration,
            activePresentation3->generation.value);

  CRecordingOutputCommandWinSystem livePlatform;
  livePlatform.presentationSurfaceIdentity = target2.surface;
  livePlatform.presentationGeometry = host.current.geometry;
  livePlatform.presentationGeometry->drawableGeneration = target3.drawable;
  livePlatform.presentationGeometry->generation = KODI::WINDOWING::PresentationGeneration{3};
  livePlatform.qualifiedOutputReadiness = QualifiedOutputPresentationReadiness::READY;
  CScopedWinSystemRegistration livePlatformRegistration{&livePlatform};

  // Production startup has a physically active GUI/runtime/presentation tuple
  // before video preparation, while the output coordinator is still empty.
  const auto& baselineRealization = baselineRuntime->WaylandTarget()->Realization();
  const OutputOwnerInstanceIdentity baselineRuntimeOwner =
      baselineRuntime->OwnerInstanceIdentity();
  const OutputSurfacePreparationProducerFacts baselineSurface{
      OutputPreparationAvailability::AVAILABLE, baselineRealization.surfaceEncoding,
      baselineRealization.channelDepth, baselineRealization.range,
      OutputPreparationSupport::UNSUPPORTED};
  ASSERT_TRUE(manager.StageVulkanExistingOutputBaseline(
      baselineRuntimeOwner, baselineRuntime->Generation(),
      baselineRuntime->WaylandTarget()->Target().Identity().surface,
      baselineRuntime->WaylandTarget()->Target().Identity().drawable,
      baselineRuntime->WaylandTarget()->Target().Identity().presentationGeneration,
      baselineRuntime->WaylandTarget()->Target().Identity().swapchainGeneration,
      baselineRuntime->WaylandTarget()->Target().Identity().executionContext.contextGeneration,
      baselineSurface));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
  // Production has already established the observer's qualification epoch by
  // the time its first preparation command is delivered. Model that non-owner
  // lifecycle event explicitly; it must not create coordinator ownership.
  ASSERT_EQ(CTestRenderManagerFlushAccess::InitializeOutputShadowQualification(manager),
            CurrentOutputMailboxResult::INVALIDATED);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));

  std::optional<OutputEnvironmentSnapshot> latestOutputEnvironment;
  const auto publishOutputRequest =
      [&](uint64_t frameSequence, uint64_t surfaceGeneration, uint8_t channelDepth,
          uint64_t targetGeneration, uint32_t targetWidth, uint32_t targetHeight,
          PresentationTargetInstance targetUse,
          float guiReferenceWhiteNits) -> std::optional<OutputTransitionCorrelation>
  {
    auto preparation = CTestRenderManagerFlushAccess::OutputPreparation(OutputEncoding::SDR_BT709);
    preparation.surface.generation = surfaceGeneration;
    preparation.surface.channelDepth = channelDepth;
    preparation.metadata.kind = OutputMetadataPreparationKind::NATIVE_SDR;
    preparation.metadata.preparedResourceGeneration = 0;
    preparation.metadata.staticMetadata = OutputPreparationSupport::UNSUPPORTED;
    preparation.metadata.nativeHlg = OutputPreparationSupport::UNSUPPORTED;
    preparation.target.generation = targetGeneration;
    preparation.target.allocationWidth = targetWidth;
    preparation.target.allocationHeight = targetHeight;
    preparation.gui.preparedResourceGeneration = 0;
    preparation.gui.sdrReferenceWhiteNits = guiReferenceWhiteNits;
    CTestRenderManagerFlushAccess::SetOutputAdapterPreparationSnapshotForTest(manager, preparation);

    auto policy =
        AuthoritativeOutputPolicy(manager, OutputEncoding::SDR_BT709, guiReferenceWhiteNits);
    latestOutputEnvironment = policy.outputEnvironment;
    auto frame =
        CTestRenderManagerFlushAccess::MakeSingleFieldPolicyFrame(1, frameSequence, policy);
    frame.targetUse = PresentationTargetUseCorrelation{targetUse.generation, targetUse.identity};
    CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
    const auto command = CTestRenderManagerFlushAccess::OutputAuthorization(manager, frame, 1);
    EXPECT_TRUE(command) << "frame=" << frame.handle.ToString();
    if (!command || !CTestRenderManagerFlushAccess::PublishOutputCommand(manager, *command))
      return std::nullopt;
    if (frameSequence == 72001)
    {
      std::string baselineInputs;
      const auto observation =
          CTestRenderManagerFlushAccess::ObserveNextOutputShadowEvent(manager, baselineInputs);
      EXPECT_TRUE(observation);
      if (observation)
      {
        EXPECT_NE(observation->classification, VideoOutputShadowClassification::REJECTED)
            << "reason=" << static_cast<int>(observation->reason)
            << " build=" << static_cast<int>(observation->buildStatus) << " " << baselineInputs;
      }
    }
    else
    {
      CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
    }
    return CTestRenderManagerFlushAccess::ShadowPendingCorrelation(manager);
  };

  const auto initialBaselineObservation =
      publishOutputRequest(72001, 10, 8, 20, 1920, 1080, *activePresentation3, 203.0F);
  EXPECT_FALSE(initialBaselineObservation);
  auto coordinatorActive = CTestRenderManagerFlushAccess::ShadowActiveOutput(manager);
  ASSERT_TRUE(coordinatorActive)
      << "pending=" << CTestRenderManagerFlushAccess::ShadowPending(manager).has_value()
      << " lastReason=" << CTestRenderManagerFlushAccess::ShadowLastReason(manager)
      << " authorization=" << CTestRenderManagerFlushAccess::ShadowHasAuthorization(manager)
      << " mailbox=" << CTestRenderManagerFlushAccess::ShadowMailboxState(manager);
  EXPECT_TRUE(coordinatorActive->ownerIdentity.IsValid());
  EXPECT_EQ(coordinatorActive->transitionGeneration, 0U)
      << "first coordinator ownership mutation must adopt the live baseline";
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));

  // Exact WSI release is independent from target 3's physical-presentation proof. Only after the
  // target-2 present fence signals may its destructively retired target become tear-down ready.
  host.states[0]->presentFenceStatus = VK_SUCCESS;
  EXPECT_TRUE(runtime2->WaylandTarget()->Target().CanDestroyForDestructiveActivation());
  const auto* releasedTarget2Record =
      runtime2->WaylandTarget()->Target().Lifecycle()->Record(target2Acquired.index);
  ASSERT_NE(releasedTarget2Record, nullptr);
  EXPECT_EQ(releasedTarget2Record->state, VulkanWaylandImageState::PRESENT_RELEASED)
      << "exact WSI release must retain PRESENT_RELEASED, not fabricate FREE";
  EXPECT_TRUE(runtime2->WaylandTarget()->Target().CanDestroy())
      << "PRESENT_RELEASED permits teardown but does not authorize image reuse";

  const auto retiringTarget2 = presentation.Snapshot().retiring;
  ASSERT_TRUE(retiringTarget2);
  const auto target2Presentation = *retiringTarget2;
  std::string target2RetirementReason;
  const auto target2RetirementEvidence = manager.ObservePresentationTargetRetirementEvidence(
      target2Presentation.generation, target2Presentation.identity, &target2RetirementReason);
  ASSERT_TRUE(target2RetirementEvidence) << target2RetirementReason;
  EXPECT_EQ(target2RetirementEvidence->frameReferences,
            PresentationTargetRetirementEvidenceState::COMPLETE);
  EXPECT_EQ(target2RetirementEvidence->guiReferences,
            PresentationTargetRetirementEvidenceState::COMPLETE);
  EXPECT_EQ(target2RetirementEvidence->realization,
            PresentationTargetRetirementEvidenceState::COMPLETE);
  EXPECT_EQ(target2RetirementEvidence->output,
            PresentationTargetRetirementEvidenceState::COMPLETE);
  manager.FrameMove();
  presentationState = presentation.Snapshot();
  ASSERT_TRUE(presentationState.terminal);
  EXPECT_EQ(presentationState.terminal->identity, target2);
  EXPECT_FALSE(presentationState.retiring);

  // A changed SDR GUI reference white is an environment successor, not a
  // surface replacement; it should keep the same active surface non-destructive.
  auto correlation2 =
      publishOutputRequest(72002, 10, 8, 20, 1920, 1080, *presentationState.active, 250.0F);
  ASSERT_TRUE(correlation2) << "active=" << CTestRenderManagerFlushAccess::ShadowHasActive(manager)
                            << " pending="
                            << CTestRenderManagerFlushAccess::ShadowPending(manager).has_value()
                            << " classification="
                            << CTestRenderManagerFlushAccess::ShadowLastClassification(manager)
                            << " reason="
                            << CTestRenderManagerFlushAccess::ShadowLastReason(manager) << " "
                            << CTestRenderManagerFlushAccess::ShadowMailboxState(manager);
  const auto pending2 = CTestRenderManagerFlushAccess::ShadowPending(manager);
  ASSERT_TRUE(pending2);
  EXPECT_EQ(pending2->contracts.surface.encoding, coordinatorActive->contracts.surface.encoding);
  EXPECT_EQ(pending2->contracts.surface.channelDepth,
            coordinatorActive->contracts.surface.channelDepth);
  EXPECT_EQ(pending2->contracts.surface.range, coordinatorActive->contracts.surface.range);
  EXPECT_FALSE(pending2->destructiveActivation);
  host.recipe.outputTransitionCorrelation = correlation2;
  ASSERT_TRUE(latestOutputEnvironment);
  host.recipe.outputEnvironment = *latestOutputEnvironment;
  host.current.outputEnvironmentIdentity = latestOutputEnvironment->Identity();
  ASSERT_TRUE(host.controller.SetRecipe(host.recipe));
  ASSERT_EQ(host.ProgressUntilSettled(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(host.controller.IsActive());
  ASSERT_EQ(host.controller.AdmittedGeneration(), 3U);
  ASSERT_EQ(host.controller.RuntimeInstanceGeneration(), 3U);
  coordinatorActive = CTestRenderManagerFlushAccess::ShadowActiveOutput(manager);
  ASSERT_TRUE(coordinatorActive);
  ASSERT_EQ(manager.GetVulkanOutputOwnerBindings(*correlation2).size(), 2U);
  const auto bindings2 = manager.GetVulkanOutputOwnerBindings(*correlation2);
  const auto targetBinding2 =
      std::find_if(bindings2.begin(), bindings2.end(),
                   [](const auto& binding)
                   {
                     return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
                            binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
                   });
  ASSERT_NE(targetBinding2, bindings2.end());
  ASSERT_TRUE(targetBinding2->requirement.HasToken());
  const auto targetToken2 = *targetBinding2->requirement.token;
  EXPECT_FALSE(coordinatorActive->resources.target.HasToken());
  EXPECT_EQ(coordinatorActive->resources.target.state,
            OutputResourceRequirementState::NOT_REQUIRED);
  ASSERT_TRUE(coordinatorActive->resources.runtimeOutputTarget);
  EXPECT_EQ(coordinatorActive->resources.runtimeOutputTarget->token, targetToken2);
  EXPECT_EQ(coordinatorActive->resources.runtimeOutputTarget->state,
            OutputResourceRequirementState::READY);

  // This output-only successor changes resource ownership without inventing a second physical
  // presentation target. It is bound to the exact ACTIVE target 3.
  host.enableExactOutputOnlyStage = true;
  auto correlation3 =
      publishOutputRequest(72003, 11, 10, 21, 1280, 720, *presentationState.active, 250.0F);
  ASSERT_TRUE(correlation3);
  host.recipe.outputTransitionCorrelation = correlation3;
  host.current = IntegratedOutputActivationHost::Snapshot(host.recipe, 3);
  host.current.surfaceIdentity = target3.surface;
  ASSERT_TRUE(host.controller.SetRecipe(host.recipe));
  const auto generation3Progress = host.ProgressUntilSettled();
  ASSERT_EQ(generation3Progress, VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(host.controller.IsActive());
  ASSERT_EQ(host.controller.AdmittedGeneration(), 3U);
  // CURRENT can report a usable predecessor while the exact output-only successor
  // is still staged. Continue bounded owner progress without bypassing any gate.
  for (unsigned int attempt = 0;
       attempt < 32 && host.controller.RuntimeInstanceGeneration() != 4U; ++attempt)
  {
    const auto progress = host.controller.Progress();
    if (attempt < 4 || attempt % 8 == 7)
      GTEST_LOG_(INFO) << "B1h_GEN4_PROGRESS attempt=" << attempt
                       << " progress=" << static_cast<int>(progress)
                       << " runtimeGeneration=" << host.controller.RuntimeInstanceGeneration()
                       << " controllerState=" << static_cast<int>(host.controller.CurrentState());
    if (progress == VulkanRuntimeGenerationProgress::UNAVAILABLE ||
        progress == VulkanRuntimeGenerationProgress::OWNER_ADMISSION_CLOSED ||
        progress == VulkanRuntimeGenerationProgress::SHUTDOWN)
      break;
  }
  ASSERT_EQ(host.controller.RuntimeInstanceGeneration(), 4U);
  ASSERT_EQ(host.controller.CurrentExecutionRuntime()->State(), VulkanRuntimeState::ACTIVE);
  coordinatorActive = CTestRenderManagerFlushAccess::ShadowActiveOutput(manager);
  ASSERT_TRUE(coordinatorActive);
  EXPECT_EQ(coordinatorActive->transitionGeneration, correlation3->transitionGeneration);
  EXPECT_EQ(manager.BeginVulkanOutputActivationDeferral(*correlation3),
            CRenderManager::VulkanOutputActivationDeferralResult::STALE_CORRELATION);
  ASSERT_TRUE(host.sawTargetRetirementBeforeRelease);
  ASSERT_EQ(host.releasedTargetTokens, (std::vector<uint64_t>{targetToken2.generation}));
  ASSERT_EQ(host.targetCompletionStatuses,
            (std::vector<OutputOwnerRetirementStatus>{OutputOwnerRetirementStatus::COMPLETE}));
  presentationState = presentation.Snapshot();
  ASSERT_TRUE(presentationState.active);
  EXPECT_FALSE(presentationState.retiring);
  EXPECT_FALSE(presentationState.preparing);
  EXPECT_EQ(presentationState.active->identity, target3);
  ASSERT_TRUE(presentationState.terminal);
  EXPECT_EQ(presentationState.terminal->identity, target2);

  // The Vulkan activation ticket already advanced the physical authority atomically with the
  // runtime publication. A later RenderManager observation must not perform a second handoff.
  livePlatform.presentationGeometry = host.current.geometry;
  renderer.presentationTargetParticipantObservation.participation =
      PresentationTargetRealizationParticipation::PARTICIPATING;
  renderer.presentationTargetParticipantObservation.realizationIdentity =
      TargetRealizationBinding(presentationState.active->generation,
                               presentationState.active->identity)
          .realizationIdentity;
  const auto liveOutputCommand = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(liveOutputCommand && liveOutputCommand->preparation);
  const auto liveOutputContracts =
      BuildVideoOutputContracts(liveOutputCommand->policy, *liveOutputCommand->preparation);
  ASSERT_TRUE(liveOutputContracts.IsValid());
  const auto liveProjection = BuildPresentationTargetOutputProjection(liveOutputContracts);
  ASSERT_TRUE(liveProjection);
  const auto liveRequirements = BuildPresentationTargetFormatAlphaRequirements(*liveProjection);
  ASSERT_TRUE(liveRequirements);
  const auto liveCandidate = BuildPresentationTargetIdentity(
      livePlatform.presentationSurfaceIdentity,
      livePlatform.presentationGeometry->drawableGeneration, *liveProjection, *liveRequirements);
  ASSERT_TRUE(liveCandidate);
  EXPECT_EQ(*liveCandidate, presentationState.active->identity);
  CTestRenderManagerFlushAccess::ReconcileLivePresentationTargetAfterRender(manager);
  presentationState = presentation.Snapshot();
  ASSERT_TRUE(presentationState.active)
      << "preparing=" << presentationState.preparing.has_value()
      << " active=" << presentationState.active.has_value()
      << " retiring=" << presentationState.retiring.has_value()
      << " terminal=" << presentationState.terminal.has_value()
      << " renderer_participation="
      << static_cast<int>(renderer.presentationTargetParticipantObservation.participation)
      << " command="
      << CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager).has_value()
      << " binding_calls=" << renderer.presentationTargetBindingCalls
      << " realization_current="
      << (renderer.presentationTargetParticipantObservation.realization
              ? renderer.presentationTargetParticipantObservation.realization->current
              : false)
      << " renderer_generation="
      << renderer.presentationTargetParticipantObservation.rendererExecutionGeneration
      << " drawable="
      << (livePlatform.presentationGeometry &&
                  livePlatform.presentationGeometry->drawableGeneration
              ? livePlatform.presentationGeometry->drawableGeneration->value
              : 0);
  EXPECT_EQ(presentationState.active->identity, target3);
  auto* target3Runtime = host.controller.CurrentExecutionRuntime();
  ASSERT_NE(target3Runtime, nullptr);
  EXPECT_EQ(target3Runtime->OutputPresentationTargetIdentity(), target3);
  EXPECT_EQ(host.controller.FindCommittedRuntimeForPresentationTarget(
                presentationState.active->generation, presentationState.active->identity),
            target3Runtime);
  if (presentationState.retiring)
  {
    EXPECT_EQ(presentationState.retiring->identity, target2);
    EXPECT_EQ(host.controller.FindCommittedRuntimeForPresentationTarget(
                  presentationState.retiring->generation,
                  presentationState.retiring->identity),
              runtime2);
    manager.FrameMove();
    presentationState = presentation.Snapshot();
  }
  ASSERT_TRUE(presentationState.terminal);
  EXPECT_EQ(presentationState.terminal->identity, target2);

  // Exercise the live Gen3 GUI target while target 3 remains the physical ACTIVE target.
  host.AdvanceFakeCompletion();
  auto* generation3Runtime = host.controller.CurrentExecutionRuntime();
  ASSERT_NE(generation3Runtime, nullptr);
  auto& generation3Frame = generation3Runtime->GuiGraph()->Frame();
  ASSERT_EQ(generation3Frame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(host.states.back()->draw.attachmentLoadOps.back(), VK_ATTACHMENT_LOAD_OP_CLEAR);
  ASSERT_EQ(generation3Frame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(generation3Frame.Poll(), VulkanGuiConsumerStatus::RECORDED);
  auto guiLease = generation3Frame.TakeCompletedLease();
  ASSERT_TRUE(guiLease);
  ASSERT_EQ(generation3Runtime->GuiGraph()->Targets().ReleaseUnconsumed(*guiLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  guiLease.reset();
  ASSERT_EQ(generation3Frame.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(host.states.back()->draw.attachmentLoadOps.back(), VK_ATTACHMENT_LOAD_OP_CLEAR);
  EXPECT_TRUE(generation3Runtime->GuiGraph()->Targets().ConsumeFullReconstructionRequest());
  ASSERT_EQ(generation3Frame.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(generation3Frame.Poll(), VulkanGuiConsumerStatus::RECORDED);
  guiLease = generation3Frame.TakeCompletedLease();
  ASSERT_TRUE(guiLease);
  ASSERT_EQ(generation3Runtime->GuiGraph()->Targets().ReleaseUnconsumed(*guiLease),
            VulkanGuiTargetPoolStatus::ACQUIRED);
  guiLease.reset();

  const auto target2OutputRetirement = CTestRenderManagerFlushAccess::ObserveOutputRetirement(
      manager, {target2Presentation.generation, target2Presentation.identity});
  EXPECT_EQ(target2OutputRetirement.status, PresentationTargetRetirementEvidenceState::COMPLETE);
  const auto bindings2AfterRetirement = manager.GetVulkanOutputOwnerBindings(*correlation2);
  EXPECT_TRUE(std::all_of(bindings2AfterRetirement.begin(), bindings2AfterRetirement.end(),
                          [](const auto& binding)
                          { return binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL; }));

  manager.FrameMove();
  presentationState = presentation.Snapshot();
  EXPECT_FALSE(presentationState.retiring);
  ASSERT_TRUE(presentationState.terminal);
  EXPECT_EQ(presentationState.terminal->identity, target2);

  auto target4 = target3;
  target4.drawable = KODI::WINDOWING::PresentationDrawableGeneration{4};
  ASSERT_TRUE(presentation.BeginPreparing(target4));
  presentationState = presentation.Snapshot();
  ASSERT_TRUE(presentationState.preparing && presentationState.active);
  EXPECT_EQ(presentationState.preparing->identity, target4);
  EXPECT_EQ(presentationState.active->identity, target3);
  coordinatorActive = CTestRenderManagerFlushAccess::ShadowActiveOutput(manager);
  ASSERT_TRUE(coordinatorActive);
  EXPECT_EQ(coordinatorActive->transitionGeneration, correlation3->transitionGeneration);

  auto correlation4 = publishOutputRequest(72004, 12, 12, 22, 640, 360,
                                             *presentationState.active, 250.0F);
  ASSERT_TRUE(correlation4);
  host.recipe.outputTransitionCorrelation = correlation4;
  host.current = IntegratedOutputActivationHost::Snapshot(host.recipe, 4);
  host.current.surfaceIdentity = target4.surface;
  ASSERT_TRUE(host.controller.SetRecipe(host.recipe));
  ASSERT_EQ(host.ProgressUntilSettled(), VulkanRuntimeGenerationProgress::CURRENT);
  ASSERT_TRUE(host.controller.IsActive());
  ASSERT_EQ(host.controller.AdmittedGeneration(), 4U);
  ASSERT_EQ(host.controller.RuntimeInstanceGeneration(), 5U);
  coordinatorActive = CTestRenderManagerFlushAccess::ShadowActiveOutput(manager);
  ASSERT_TRUE(coordinatorActive);
  EXPECT_EQ(coordinatorActive->transitionGeneration, correlation4->transitionGeneration);
  ASSERT_EQ(host.releasedTargetTokens.size(), 2U);
  EXPECT_EQ(host.targetCompletionStatuses,
            (std::vector<OutputOwnerRetirementStatus>{OutputOwnerRetirementStatus::COMPLETE,
                                                       OutputOwnerRetirementStatus::COMPLETE}));

  host.observeShutdownGates = true;
  host.controller.RequestShutdown();
  const auto firstShutdownProgress = host.controller.Progress();
  GTEST_LOG_(INFO) << "C5-R1G_FIRST_SHUTDOWN_GATE progress="
                   << static_cast<int>(firstShutdownProgress)
                   << " foundationGateQueries=" << host.shutdownFoundationGateQueries
                   << " ownerProgressCalls=" << host.shutdownOwnerProgressCalls
                   << " ownerProgressQuiescent=" << host.shutdownOwnerProgressSawQuiescent;
  if (host.shutdownFoundationGateQueries != 0)
    GTEST_LOG_(INFO) << "C5-R1G_FOUNDATION_GATE localQuiescent="
                     << host.shutdownLocalQuiescentAtGate
                     << " foundationQuiescent=" << host.shutdownFoundationQuiescentAtGate;
  for (const auto& binding : host.shutdownOwnerBindings)
    GTEST_LOG_(INFO) << "C5-R1G_SHUTDOWN_OWNER_BINDING kind="
                     << static_cast<int>(binding.kind)
                     << " lifecycle=" << static_cast<int>(binding.lifecycle)
                     << " activeOwner=" << binding.currentOwner
                     << " runtimeOwner=" << binding.runtimeOwner
                     << " tokenGeneration=" << binding.tokenGeneration;
  ASSERT_EQ(firstShutdownProgress, VulkanRuntimeGenerationProgress::WAITING);
  ASSERT_TRUE(host.shutdownFoundationGateQueries != 0 ||
              host.shutdownOwnerProgressCalls != 0)
      << "shutdown waited before either quiescence authority or owner-resource progression";
  ASSERT_EQ(host.shutdownFoundationGateQueries, 0U)
      << "the first WAITING gate was not external-owner retirement";
  ASSERT_EQ(host.shutdownOwnerProgressCalls, 1U);
  ASSERT_TRUE(host.shutdownOwnerProgressSawQuiescent);
  ASSERT_EQ(host.shutdownOwnerBindings.size(), 2U);
  EXPECT_EQ(host.shutdownOwnerBindings[0].kind, OutputResourceKind::SURFACE);
  EXPECT_EQ(host.shutdownOwnerBindings[1].kind, OutputResourceKind::RUNTIME_OUTPUT_TARGET);
  EXPECT_TRUE(std::all_of(host.shutdownOwnerBindings.begin(), host.shutdownOwnerBindings.end(),
                          [](const auto& binding)
                          { return binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE; }));

  const auto shutdownPresentation = presentation.Snapshot();
  ASSERT_TRUE(shutdownPresentation.active);
  auto* physicalOwnerRuntime = host.controller.FindCommittedRuntimeForPresentationTarget(
      shutdownPresentation.active->generation, shutdownPresentation.active->identity);
  ASSERT_NE(physicalOwnerRuntime, nullptr);
  EXPECT_EQ(physicalOwnerRuntime->OutputPresentationTargetIdentity(),
            shutdownPresentation.active->identity);
  ASSERT_TRUE(physicalOwnerRuntime->OutputTransitionProvenance());
  EXPECT_EQ(*physicalOwnerRuntime->OutputTransitionProvenance(), *correlation4);

  const auto finalOutputOwner = coordinatorActive->ownerIdentity;
  ASSERT_TRUE(finalOutputOwner.IsValid());
  const auto activeBindings = manager.GetVulkanOutputOwnerBindings(finalOutputOwner);
  ASSERT_EQ(activeBindings.size(), 2U);
  for (const auto& binding : activeBindings)
  {
    EXPECT_EQ(binding.correlation, correlation4);
    EXPECT_EQ(binding.currentOwner, finalOutputOwner);
    EXPECT_EQ(binding.ownerInstanceIdentity, physicalOwnerRuntime->OwnerInstanceIdentity());
    EXPECT_EQ(binding.lifecycle, OutputOwnerBindingLifecycle::ACTIVE);
  }

  const auto retirement = CTestRenderManagerFlushAccess::BeginFinalShutdownRetirement(
      manager, physicalOwnerRuntime->OwnerInstanceIdentity());
  ASSERT_EQ(retirement.code, OutputCoordinatorResultCode::RETIREMENT_UPDATED);
  const auto retiringBindings = manager.GetVulkanOutputOwnerBindings(finalOutputOwner);
  ASSERT_EQ(retiringBindings.size(), activeBindings.size());
  EXPECT_TRUE(std::all_of(retiringBindings.begin(), retiringBindings.end(),
                          [&correlation4, &finalOutputOwner, physicalOwnerRuntime](const auto& b)
                          {
                            return b.correlation == correlation4 &&
                                   b.currentOwner == finalOutputOwner &&
                                   b.ownerInstanceIdentity ==
                                       physicalOwnerRuntime->OwnerInstanceIdentity() &&
                                   b.lifecycle == OutputOwnerBindingLifecycle::RETIRING;
                          }));

  EXPECT_EQ(host.ProgressUntilSettled(), VulkanRuntimeGenerationProgress::SHUTDOWN);
  EXPECT_FALSE(host.controller.IsActive());
  EXPECT_EQ(host.controller.CurrentExecutionRuntime(), nullptr);
  EXPECT_TRUE(host.sawSurfaceRetirementBeforeRelease);
  EXPECT_TRUE(host.sawTargetRetirementBeforeRelease);
  ASSERT_EQ(host.releasedSurfaceTokens.size(), 1U);
  ASSERT_EQ(host.releasedTargetTokens.size(), 3U);
  EXPECT_EQ(host.surfaceCompletionStatuses,
            (std::vector<OutputOwnerRetirementStatus>{OutputOwnerRetirementStatus::UPDATED}));
  EXPECT_EQ(host.targetCompletionStatuses,
            (std::vector<OutputOwnerRetirementStatus>{OutputOwnerRetirementStatus::COMPLETE,
                                                       OutputOwnerRetirementStatus::COMPLETE,
                                                       OutputOwnerRetirementStatus::COMPLETE}));
  const auto terminalBindings = manager.GetVulkanOutputOwnerBindings(finalOutputOwner);
  ASSERT_EQ(terminalBindings.size(), activeBindings.size());
  EXPECT_TRUE(std::all_of(terminalBindings.begin(), terminalBindings.end(),
                          [](const auto& binding)
                          { return binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL; }));
}

TEST(TestRenderManagerIntegratedWaylandRuntimeRetirement,
     UncorrelatedRuntimeReplacementCannotSupersedeOutstandingInitialPresentation)
{
  using namespace KODI::VIDEO;
  using namespace KODI::RENDERING::VULKAN;
  using KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  CWinSystemWaylandVulkan system;
  auto& presentation = system.GetPresentationTargetAuthority();
  auto& colorPolicy = system.GetVideoColorPolicyAuthority();
  auto& outputPreparation = system.GetVideoOutputPreparationAuthority();
  CTestRenderMsg renderMsg;
  CDVDClock clock;
  CRenderManager manager(clock, &renderMsg, presentation, colorPolicy, outputPreparation);
  struct RendererReset
  {
    CRenderManager& manager;
    ~RendererReset() { static_cast<void>(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr)); }
  } rendererReset{manager};
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::UsesAuthorities(manager, presentation, colorPolicy,
                                                              outputPreparation));

  [[maybe_unused]] const auto reconcileSuccessorThroughRenderManager =
      [&](const PresentationTargetInstance& successor,
          const PresentationTargetInstance& retainedActive, uint64_t drawableGeneration,
          uint32_t width, uint32_t height, double scale, uint64_t frameSequence) {
        CRecordingOutputCommandWinSystem livePlatform;
        livePlatform.presentationSurfaceIdentity =
            KODI::WINDOWING::PresentationSurfaceIdentity{1};
        livePlatform.presentationGeometry =
            KODI::WINDOWING::PresentationGeometry{{static_cast<int>(width),
                                                  static_cast<int>(height)},
                                                 {static_cast<int>(width),
                                                  static_cast<int>(height)},
                                                 {static_cast<int>(width),
                                                  static_cast<int>(height)},
                                                 scale,
                                                 KODI::WINDOWING::PresentationGeneration{
                                                     drawableGeneration},
                                                 KODI::WINDOWING::PresentationDrawableGeneration{
                                                     drawableGeneration}};
        livePlatform.qualifiedOutputReadiness =
            QualifiedOutputPresentationReadiness::READY;
        CScopedWinSystemRegistration livePlatformRegistration{&livePlatform};

        CTestRenderManagerFlushAccess::SetOutputPreparation(
            manager, CTestRenderManagerFlushAccess::OutputPreparation(
                         OutputEncoding::SDR_BT709));
        const auto outputPolicy = AuthoritativeOutputPolicy(manager, OutputEncoding::SDR_BT709);
        auto frame = CTestRenderManagerFlushAccess::MakeSingleFieldPolicyFrame(
            1, frameSequence, outputPolicy);
        frame.targetUse =
            PresentationTargetUseCorrelation{retainedActive.generation, retainedActive.identity};
        renderer.presentationTargetParticipantObservation.participation =
            PresentationTargetRealizationParticipation::PARTICIPATING;
        renderer.presentationTargetParticipantObservation.realizationIdentity =
            TargetRealizationBinding(successor.generation, successor.identity)
                .realizationIdentity;
        const bool authorizationPublished =
            CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
                manager, frame, 1);
        EXPECT_TRUE(authorizationPublished);
        if (!authorizationPublished)
          return false;
        CTestRenderManagerFlushAccess::DrainOutputShadow(manager);

        auto command = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
        if (!command)
          command = CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
        EXPECT_TRUE(command);
        EXPECT_TRUE(command && command->preparation);
        if (!command || !command->preparation)
          return false;
        const auto contracts = BuildVideoOutputContracts(command->policy, *command->preparation);
        const auto& pending = CTestRenderManagerFlushAccess::ShadowPending(manager);
        EXPECT_TRUE(pending);
        if (pending && contracts.IsValid())
        {
          EXPECT_TRUE(HasSameVideoOutputContracts(pending->contracts, contracts.contracts));
        }
        const auto projection = contracts.IsValid()
                                    ? BuildPresentationTargetOutputProjection(contracts)
                                    : std::nullopt;
        const auto requirements = projection
                                      ? BuildPresentationTargetFormatAlphaRequirements(*projection)
                                      : std::nullopt;
        const auto candidateIdentity =
            projection && requirements
                ? BuildPresentationTargetIdentity(
                      *livePlatform.presentationSurfaceIdentity,
                      KODI::WINDOWING::PresentationDrawableGeneration{drawableGeneration},
                      *projection, *requirements)
                : std::nullopt;
        EXPECT_TRUE(candidateIdentity);
        if (candidateIdentity)
        {
          EXPECT_EQ(*candidateIdentity, successor.identity);
        }
        if (!candidateIdentity || *candidateIdentity != successor.identity)
          return false;

        if (system.UsesPlatformPresentationActivation())
        {
          const auto after = presentation.Snapshot();
          EXPECT_TRUE(after.active);
          EXPECT_FALSE(after.preparing);
          return after.active && after.active->generation == successor.generation &&
                 after.active->identity == successor.identity;
        }

        CTestRenderManagerFlushAccess::ReconcileLivePresentationTargetAfterRender(manager);
        EXPECT_GT(renderer.presentationTargetBindingCalls, 0U);
        const auto after = presentation.Snapshot();
        EXPECT_TRUE(after.active);
        if (after.active)
        {
          EXPECT_EQ(after.active->identity, successor.identity);
        }
        return after.active && after.active->generation == successor.generation &&
               after.active->identity == successor.identity;
      };

  VideoColorPolicySnapshots colorSnapshot;
  colorSnapshot.hasOutputEnvironment = true;
  colorSnapshot.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  colorSnapshot.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  colorSnapshot.outputEnvironment.range = OutputColorRange::FULL;
  colorSnapshot.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  colorSnapshot.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  colorSnapshot.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::SYSTEM_POLICY;
  ASSERT_TRUE(colorPolicy.Publish(colorSnapshot).HasValidGenerations());
  ASSERT_EQ(outputPreparation.PublishSurface(
                {1, OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::SDR, 8,
                 OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED})
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(outputPreparation
                .PublishImageDescription(
                    {1, OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::SDR,
                     OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
                     OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED,
                     OutputPreparationSupport::UNSUPPORTED, 0,
                     OutputMetadataPreparationKind::NATIVE_SDR})
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(outputPreparation
                .PublishGui({1, OutputPreparationAvailability::AVAILABLE,
                             GuiCompositeEncoding::SDR_DIRECT, 203.0F, OutputColorRange::FULL,
                             OutputPreparationSupport::UNSUPPORTED, 0})
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);

  ASSERT_EQ(system.PublishGuiPresentationTarget(KODI::WINDOWING::PresentationSurfaceIdentity{1},
                                                KODI::WINDOWING::PresentationDrawableGeneration{1}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto targetState = presentation.Snapshot();
  ASSERT_TRUE(targetState.preparing);
  EXPECT_FALSE(targetState.active);
  EXPECT_FALSE(targetState.retiring);
  const auto identity1 = targetState.preparing->identity;
  ASSERT_EQ(system.PublishGuiPresentationTarget(KODI::WINDOWING::PresentationSurfaceIdentity{1},
                                                KODI::WINDOWING::PresentationDrawableGeneration{2}),
            PresentationTargetCoordinatorResult::ACCEPTED);
  targetState = presentation.Snapshot();
  ASSERT_TRUE(targetState.preparing);
  EXPECT_FALSE(targetState.active);
  EXPECT_FALSE(targetState.retiring);
  ASSERT_TRUE(targetState.terminal);
  EXPECT_EQ(targetState.terminal->identity, identity1);
  EXPECT_EQ(targetState.preparing->generation.value, 2U);
  const auto identity2 = targetState.preparing->identity;

  // Geometry churn before any physical realization cancels target 1. The first runtime is
  // built for PREPARING target 2; no ghost ACTIVE/RETIRING roles are fabricated.

  IntegratedWaylandRuntimeHost host{system};
  host.renderManager = &manager;
  host.current = IntegratedWaylandRuntimeHost::Snapshot(host.recipe, 2, 2259, 1271, 1.0);
  ASSERT_TRUE(host.controller.SetRecipe(host.recipe));
  const auto initialRuntimeProgress = host.controller.Progress();
  ASSERT_EQ(initialRuntimeProgress, VulkanRuntimeGenerationProgress::CURRENT)
      << "buildStatus=" << host.lastBuildStatus
      << " hostAttempted=" << host.hostActivationAttempted
      << " hostReturned=" << host.hostActivationReturned
      << " candidatePrepared=" << host.hostCandidatePrepared
      << " candidateIdentityValid=" << host.hostCandidateIdentityValid
      << " matchPreparing=" << host.hostCandidateMatchesPreparing
      << " matchActive=" << host.hostCandidateMatchesActive
      << " hadRetiring=" << host.hostHadRetiring
      << " hostCommit=" << host.hostCommitCalled
      << " hostCancelled=" << host.hostActivationCancelled
      << " hostTicketCurrent=" << host.hostTicketCurrentAtCheck
      << " runtimePublished=" << host.runtimePublishedCalled
      << " outputActivationCommitted=" << host.outputActivationCommittedCalled
      << " authorityActive=" << presentation.Snapshot().active.has_value()
      << " authorityPreparing=" << presentation.Snapshot().preparing.has_value()
      << " authorityRetiring=" << presentation.Snapshot().retiring.has_value();
  ASSERT_TRUE(host.controller.IsActive());
  ASSERT_EQ(host.controller.AdmittedGeneration(), 2U);
  ASSERT_EQ(host.controller.RuntimeInstanceGeneration(), 1U);
  ASSERT_EQ(host.controller.CurrentExecutionRuntime()->State(), VulkanRuntimeState::ACTIVE);
  ASSERT_EQ(host.outputPublicationGenerations.back(), 1U);
  ASSERT_EQ(host.outputResolutions.size(), 1U);
  EXPECT_TRUE(host.outputResolutions.back().hadPreparing);
  ASSERT_TRUE(host.outputResolutions.back().preparing);
  EXPECT_EQ(host.outputResolutions.back().preparing->identity, identity2);
  EXPECT_FALSE(host.outputResolutions.back().active);
  EXPECT_FALSE(host.outputResolutions.back().retiring);
  ASSERT_TRUE(host.outputResolutions.back().resolved);
  EXPECT_EQ(host.outputResolutions.back().resolved->presentationTargetIdentity, identity2);
  EXPECT_EQ(host.outputResolutions.back().resolved->presentationGeneration,
            host.outputResolutions.back().preparing->generation.value);

  auto& firstState = *host.states.back();
  auto* firstRuntime = host.controller.CurrentExecutionRuntime();
  auto& firstGui = firstRuntime->GuiGraph()->Frame();
  ASSERT_EQ(firstGui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(firstGui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  for (unsigned int attempt = 0; attempt < 24 && firstState.presents == 0; ++attempt)
  {
    host.UseLatestNativeState();
    firstRuntime->ProgressNativeFrameWork();
    static_cast<void>(firstRuntime->PresentCompletedNativeFrame());
  }
  ASSERT_EQ(firstState.presents, 1U);
  EXPECT_GT(firstState.acquisitions, 0U);
  EXPECT_GT(firstState.outputDrawCalls, 0U);

  firstState.autoComplete = false;
  ASSERT_EQ(firstGui.BeginFrame(), VulkanGuiFrameStatus::SUCCESS);
  ASSERT_EQ(firstGui.EndFrame(), VulkanGuiFrameStatus::SUCCESS);
  EXPECT_TRUE(host.controller.CurrentExecutionRuntime()->ObserveOutstandingOwnership().gui);

  // The first target has a submitted native present but no exact wp_presentation result. The
  // host fixture does not deliver compositor feedback, so its activation ticket must continue
  // to hold PTA admission closed; queue-present success cannot authorize a drawable successor.
  EXPECT_EQ(system.PublishGuiPresentationTarget(
                KODI::WINDOWING::PresentationSurfaceIdentity{1},
                KODI::WINDOWING::PresentationDrawableGeneration{3}),
            PresentationTargetCoordinatorResult::SLOT_OCCUPIED);
  targetState = presentation.Snapshot();
  ASSERT_TRUE(targetState.preparing);
  EXPECT_FALSE(targetState.active);
  EXPECT_FALSE(targetState.retiring);
  EXPECT_EQ(targetState.preparing->identity, identity2);
  EXPECT_EQ(targetState.preparing->generation.value, 2U);
  EXPECT_EQ(host.controller.CurrentExecutionRuntime(), firstRuntime);
  EXPECT_EQ(firstState.presents, 1U);
}

TEST(TestRenderManagerPresentationTargetRetirementApplication,
     FrameMoveProgressesEligibleRetirementWhileNoFrameIsRendered)
{
  using namespace KODI::VIDEO;

  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  auto* renderer = new CTestSubmissionRenderer(RendererSubmissionStatus::ACCEPTED,
                                                RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, renderer));
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);

  auto first = CTestRenderManagerFlushAccess::Target();
  auto second = first;
  auto third = first;
  auto fourth = first;
  second.drawable.value = first.drawable.value + 1;
  third.drawable.value = first.drawable.value + 2;
  fourth.drawable.value = first.drawable.value + 3;

  ASSERT_EQ(context.presentationTargetAuthority.PublishSemanticTarget(first),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(context.presentationTargetAuthority.PublishSemanticTarget(second),
            PresentationTargetCoordinatorResult::ACCEPTED);
  EXPECT_EQ(context.presentationTargetAuthority.PublishSemanticTarget(third),
            PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED);

  const auto before = context.presentationTargetAuthority.Snapshot();
  ASSERT_TRUE(before.preparing);
  ASSERT_TRUE(before.active);
  ASSERT_TRUE(before.retiring);
  EXPECT_EQ(before.preparing->identity, third);
  EXPECT_EQ(before.active->identity, second);
  EXPECT_EQ(before.retiring->identity, first);

  // FrameMove is the ordinary update/reaper path. It does not submit or render a
  // synthetic frame, and applies only the independently observed retirement evidence.
  manager.FrameMove();

  const auto after = context.presentationTargetAuthority.Snapshot();
  EXPECT_TRUE(after.preparing);
  EXPECT_TRUE(after.active);
  EXPECT_FALSE(after.retiring);
  EXPECT_EQ(after.preparing->identity, third);
  EXPECT_EQ(after.active->identity, second);
  ASSERT_TRUE(after.terminal);
  EXPECT_EQ(after.terminal->identity, first);

  // The normal platform semantic publication path retries the exact prepared
  // successor after the retirement slot becomes free. Activation advances the
  // old ACTIVE target into RETIRING; it does not skip that role.
  EXPECT_EQ(context.presentationTargetAuthority.PublishSemanticTarget(third),
            PresentationTargetCoordinatorResult::ACCEPTED);
  auto secondCycle = context.presentationTargetAuthority.Snapshot();
  ASSERT_TRUE(secondCycle.active);
  ASSERT_TRUE(secondCycle.retiring);
  EXPECT_FALSE(secondCycle.preparing);
  EXPECT_EQ(secondCycle.active->identity, third);
  EXPECT_EQ(secondCycle.retiring->identity, second);

  EXPECT_EQ(context.presentationTargetAuthority.PublishSemanticTarget(fourth),
            PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED);
  auto secondCycleDeferred = context.presentationTargetAuthority.Snapshot();
  ASSERT_TRUE(secondCycleDeferred.preparing);
  ASSERT_TRUE(secondCycleDeferred.active);
  ASSERT_TRUE(secondCycleDeferred.retiring);
  EXPECT_EQ(secondCycleDeferred.preparing->identity, fourth);
  EXPECT_EQ(secondCycleDeferred.active->identity, third);
  EXPECT_EQ(secondCycleDeferred.retiring->identity, second);

  manager.FrameMove();
  auto secondCycleRetired = context.presentationTargetAuthority.Snapshot();
  ASSERT_TRUE(secondCycleRetired.preparing);
  ASSERT_TRUE(secondCycleRetired.active);
  EXPECT_FALSE(secondCycleRetired.retiring);
  ASSERT_TRUE(secondCycleRetired.terminal);
  EXPECT_EQ(secondCycleRetired.terminal->identity, second);

  EXPECT_EQ(context.presentationTargetAuthority.PublishSemanticTarget(fourth),
            PresentationTargetCoordinatorResult::ACCEPTED);
  const auto finalState = context.presentationTargetAuthority.Snapshot();
  ASSERT_TRUE(finalState.active);
  ASSERT_TRUE(finalState.retiring);
  EXPECT_FALSE(finalState.preparing);
  EXPECT_EQ(finalState.active->identity, fourth);
  EXPECT_EQ(finalState.retiring->identity, third);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerPresentationTargetRetirementEvidence,
     ExactRetiringTargetCollectsWithoutLifecycleMutation)
{
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::RetireTarget(manager, identity);

  const auto evidence =
      manager.ObservePresentationTargetRetirementEvidence(generation, identity);
  ASSERT_TRUE(evidence);
  EXPECT_EQ(evidence->frameReferences,
            KODI::VIDEO::PresentationTargetRetirementEvidenceState::COMPLETE);
  EXPECT_EQ(evidence->guiReferences,
            KODI::VIDEO::PresentationTargetRetirementEvidenceState::COMPLETE);
  EXPECT_EQ(evidence->realization,
            KODI::VIDEO::PresentationTargetRetirementEvidenceState::COMPLETE);
  EXPECT_EQ(evidence->output,
            KODI::VIDEO::PresentationTargetRetirementEvidenceState::COMPLETE);

  const auto finalSnapshot = CTestRenderManagerFlushAccess::PresentationTargetSnapshot(manager);
  ASSERT_TRUE(finalSnapshot.retiring);
  EXPECT_EQ(finalSnapshot.retiring->generation, generation);
  EXPECT_FALSE(finalSnapshot.terminal);
}

TEST(TestRenderManagerPresentationTargetRetirementEvidence,
     DetachTransfersExactVideoRetirementFactsToApplicationOwner)
{
  using namespace KODI::VIDEO;
  using namespace KODI::WINDOWING::WAYLAND;
  using KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;

  CScopedProcessThreadMessenger processThread;
  CWinSystemWaylandVulkan system;
  CScopedWinSystemRegistration winSystemRegistration{&system};
  ASSERT_TRUE(WaylandVulkanOutputRealizationTestAccess::EstablishOwnerThread(system));

  auto& presentation = system.GetPresentationTargetAuthority();
  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto preparing = presentation.BeginPreparing(identity);
  ASSERT_TRUE(preparing);
  const PresentationTargetActivationEvidence activation{
      *preparing, identity, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto activationTicket = presentation.PrepareActivation(activation, std::nullopt);
  ASSERT_TRUE(activationTicket);
  ASSERT_EQ(presentation.CommitActivation(*activationTicket),
            PresentationTargetCoordinatorResult::ACCEPTED);
  ASSERT_EQ(presentation.BeginRetirement(*preparing),
            PresentationTargetCoordinatorResult::ACCEPTED);

  auto& transitionService = system.GetVideoOutputTransitionService();
  CTestRenderMsg renderMsg;
  CDVDClock clock;
  CRenderManager manager(clock, &renderMsg, presentation,
                         system.GetVideoColorPolicyAuthority(),
                         system.GetVideoOutputPreparationAuthority(), transitionService);
  auto* renderer = new CTestSubmissionRenderer(RendererSubmissionStatus::ACCEPTED,
                                                RendererSubmissionCapacity::AVAILABLE);
  renderer->presentationTargetBinding = TargetRealizationBinding(*preparing, identity);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, renderer));
  const PresentationTargetRealizationParticipantIdentity participant{
      *preparing, identity, CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager)};
  renderer->presentationTargetReplacementRetirementResult = {
      DisplacedPresentationTargetRealizationTerminalityStatus::TERMINAL, participant};
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::UnInit(manager));
  EXPECT_FALSE(WaylandVulkanOutputRealizationTestAccess::RenderManagerAttached(system));
  const auto detachedFacts = transitionService.ObservePresentationTargetVideoRetirement(
      *preparing, identity);
  ASSERT_TRUE(detachedFacts.frameReferences);
  EXPECT_EQ(*detachedFacts.frameReferences, PresentationTargetRetirementEvidenceState::COMPLETE);
  ASSERT_EQ(detachedFacts.realizations.size(), 1U);
  EXPECT_EQ(detachedFacts.realizations.front(), participant);
  ASSERT_EQ(detachedFacts.terminalities.size(), 1U);
  EXPECT_EQ(detachedFacts.terminalities.front(), participant);

  auto stillRetiring = presentation.Snapshot();
  ASSERT_TRUE(stillRetiring.retiring);
  EXPECT_FALSE(stillRetiring.terminal)
      << "RenderManager detach contributes evidence but is not itself physical terminality";
  WaylandVulkanOutputRealizationTestAccess::ProgressPresentationTargetRetirement(system);
  const auto terminal = presentation.Snapshot();
  EXPECT_FALSE(terminal.retiring);
  ASSERT_TRUE(terminal.terminal);
  EXPECT_EQ(terminal.terminal->generation, *preparing);
  EXPECT_EQ(terminal.terminal->identity, identity);
}

TEST(TestRenderManagerPresentationTargetRetirementEvidence, WrongTargetIsRejected)
{
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::RetireTarget(manager, identity);

  EXPECT_FALSE(manager.ObservePresentationTargetRetirementEvidence({generation.value + 1}, identity));
  EXPECT_FALSE(manager.ObservePresentationTargetRetirementEvidence(generation, {}));
}

TEST(TestRenderManagerPresentationTargetRetirementApplication,
     CompleteExactRetiringTargetBecomesTerminal)
{
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::RetireTarget(manager, identity);

  CTestRenderManagerFlushAccess::ApplyPresentationTargetRetirementProgress(manager);

  const auto snapshot = CTestRenderManagerFlushAccess::PresentationTargetSnapshot(manager);
  EXPECT_FALSE(snapshot.retiring);
  ASSERT_TRUE(snapshot.terminal);
  EXPECT_EQ(snapshot.terminal->generation, generation);
  EXPECT_EQ(snapshot.terminal->identity, identity);
}

TEST(TestRenderManagerPresentationTargetRetirementEvidence,
     DisplacedTerminalityDoesNotShortCircuitLiveNonterminalRealization)
{
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::RetireTarget(manager, identity);
  const auto currentGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  const auto binding = TargetRealizationBinding(generation, identity);
  renderer.presentationTargetParticipantObservation = TargetParticipant(
      binding, KODI::VIDEO::PresentationTargetRealizationLifecycle::RETIRING, true);
  renderer.presentationTargetBinding = binding;

  CTestRenderManagerFlushAccess::AddTargetRealizationProvenance(
      manager, {generation, identity, 71});
  CTestRenderManagerFlushAccess::AddDisplacedTargetTerminality(
      manager, {generation, identity, 71});
  CTestRenderManagerFlushAccess::AddTargetRealizationProvenance(
      manager, {generation, identity, currentGeneration});

  const auto evidence = manager.ObservePresentationTargetRetirementEvidence(generation, identity);
  ASSERT_TRUE(evidence);
  EXPECT_EQ(evidence->realization,
            KODI::VIDEO::PresentationTargetRetirementEvidenceState::OUTSTANDING);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerPresentationTargetRetirementEvidence,
     DisplacedTerminalityCompletesWhenLiveSuccessorNeverRealizedTarget)
{
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::RetireTarget(manager, identity);
  auto successorIdentity = identity;
  successorIdentity.drawable = KODI::WINDOWING::PresentationDrawableGeneration{20};
  const auto successorBinding = TargetRealizationBinding({generation.value + 1}, successorIdentity);
  renderer.presentationTargetParticipantObservation = TargetParticipant(
      successorBinding, KODI::VIDEO::PresentationTargetRealizationLifecycle::READY, false);
  renderer.presentationTargetBinding = successorBinding;

  CTestRenderManagerFlushAccess::AddTargetRealizationProvenance(
      manager, {generation, identity, 71});
  CTestRenderManagerFlushAccess::AddDisplacedTargetTerminality(
      manager, {generation, identity, 71});

  const auto evidence = manager.ObservePresentationTargetRetirementEvidence(generation, identity);
  ASSERT_TRUE(evidence);
  EXPECT_EQ(evidence->realization,
            KODI::VIDEO::PresentationTargetRetirementEvidenceState::COMPLETE);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerPresentationTargetRetirementEvidence,
     EveryDisplacedRendererGenerationRequiresItsOwnTerminalFact)
{
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::RetireTarget(manager, identity);

  CTestRenderManagerFlushAccess::AddTargetRealizationProvenance(
      manager, {generation, identity, 71});
  CTestRenderManagerFlushAccess::AddTargetRealizationProvenance(
      manager, {generation, identity, 72});
  CTestRenderManagerFlushAccess::AddDisplacedTargetTerminality(
      manager, {generation, identity, 71});
  EXPECT_FALSE(manager.ObservePresentationTargetRetirementEvidence(generation, identity));

  CTestRenderManagerFlushAccess::AddDisplacedTargetTerminality(
      manager, {generation, identity, 72});
  const auto evidence = manager.ObservePresentationTargetRetirementEvidence(generation, identity);
  ASSERT_TRUE(evidence);
  EXPECT_EQ(evidence->realization,
            KODI::VIDEO::PresentationTargetRetirementEvidenceState::COMPLETE);
}

TEST(TestRenderManagerPresentationTargetRetirementApplication,
     TerminalizationCleansExactDisplacedFactsOnlyAfterMarkTerminal)
{
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::RetireTarget(manager, identity);

  CTestRenderManagerFlushAccess::AddTargetRealizationProvenance(
      manager, {generation, identity, 71});
  CTestRenderManagerFlushAccess::AddDisplacedTargetTerminality(
      manager, {generation, identity, 71});
  CTestRenderManagerFlushAccess::ApplyPresentationTargetRetirementProgress(manager);

  EXPECT_EQ(CTestRenderManagerFlushAccess::TargetRealizationProvenanceCount(
                manager, generation, identity),
            0U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::DisplacedTargetTerminalityCount(
                manager, generation, identity),
            0U);
}

TEST(TestRenderManagerConfigure,
     ActiveDisplacedBindingIsTerminalizedBeforeReplacementRendererIsConstructed)
{
  // Scoped: a process-thread mark left on the global messenger leaks into later tests.
  CScopedProcessThreadMessenger processThreadMessenger;
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  VideoPicture picture;
  CTestRenderManagerFlushAccess::PrepareRenderThreadConfigurationForTest(
      manager, picture, 24.0F, 0, 3);

  CScopedReplacementRendererFactory factory;
  bool oldDestroyed{};
  auto* old = new CTestSubmissionRenderer(RendererSubmissionStatus::ACCEPTED,
                                          RendererSubmissionCapacity::AVAILABLE);
  old->destructionObserver = [&] { oldDestroyed = true; };
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, old));

  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::ActivateTarget(manager, identity);
  const auto binding = TargetRealizationBinding(generation, identity);
  old->presentationTargetBinding = binding;
  size_t retirementCalls{};
  KODI::VIDEO::PresentationTargetGeneration retiredGeneration;
  KODI::VIDEO::PresentationTargetIdentity retiredIdentity;
  old->presentationTargetReplacementRetirementObserver = [&]
  {
    ++retirementCalls;
    retiredGeneration = old->replacementRetirementTargetGeneration;
    retiredIdentity = old->replacementRetirementTargetIdentity;
  };
  old->presentationTargetReplacementRetirementResult =
      KODI::VIDEO::DisplacedPresentationTargetRealizationRetirementResult{
      KODI::VIDEO::DisplacedPresentationTargetRealizationTerminalityStatus::TERMINAL,
      KODI::VIDEO::PresentationTargetRealizationParticipantIdentity{
          generation, identity, CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager)}};

  EXPECT_TRUE(CTestRenderManagerFlushAccess::RunRenderThreadConfigure(manager));
  EXPECT_EQ(retirementCalls, 1U);
  EXPECT_EQ(retiredGeneration, generation);
  EXPECT_EQ(retiredIdentity, identity);
  EXPECT_TRUE(oldDestroyed);
  EXPECT_EQ(g_replacementFactoryCalls, 1U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::UsesRenderer(manager, g_replacementCandidate));

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
  delete g_replacementCandidate;
}

TEST(TestRenderManagerConfigure,
     NonterminalDisplacedBindingDefersReplacementWithoutConstructingSuccessor)
{
  // Scoped: a process-thread mark left on the global messenger leaks into later tests.
  CScopedProcessThreadMessenger processThreadMessenger;
  PresentationTargetRetirementTestContext context;
  auto& manager = context.manager;
  VideoPicture picture;
  CTestRenderManagerFlushAccess::PrepareRenderThreadConfigurationForTest(
      manager, picture, 24.0F, 0, 3);

  CScopedReplacementRendererFactory factory;
  bool oldDestroyed{};
  auto* old = new CTestSubmissionRenderer(RendererSubmissionStatus::ACCEPTED,
                                          RendererSubmissionCapacity::AVAILABLE);
  old->destructionObserver = [&] { oldDestroyed = true; };
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, old));

  const auto identity = CTestRenderManagerFlushAccess::Target();
  const auto generation = CTestRenderManagerFlushAccess::ActivateTarget(manager, identity);
  old->presentationTargetBinding = TargetRealizationBinding(generation, identity);
  old->presentationTargetReplacementRetirementResult =
      KODI::VIDEO::DisplacedPresentationTargetRealizationRetirementResult{
      KODI::VIDEO::DisplacedPresentationTargetRealizationTerminalityStatus::RETRY_LATER,
      std::nullopt};

  EXPECT_FALSE(CTestRenderManagerFlushAccess::RunRenderThreadConfigure(manager));
  EXPECT_EQ(old->presentationTargetReplacementRetirementCalls, 1U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::UsesRenderer(manager, old));
  EXPECT_FALSE(oldDestroyed);
  EXPECT_EQ(g_replacementFactoryCalls, 0U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::DisplacedTargetTerminalityCount(
                manager, generation, identity),
            0U);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
  delete old;
}

TEST(TestRenderManagerPresentationFrame, PreservesExactPictureFactsIndependently)
{
  VideoPicture picture;
  picture.identity = {3, 17, 29};
  picture.sourcePacketSequence = 41;
  picture.sourceColorState.classification = KODI::VIDEO::VideoSourceClassification::HDR10;
  picture.sourceCodedFormat.codec = {
      "h264", KODI::VIDEO::VideoSourceFactAvailability::KNOWN,
      KODI::VIDEO::VideoSourceFactOrigin::CODEC};
  picture.sourceScanState = {
      KODI::VIDEO::VideoSourceScanType::INTERLACED, KODI::VIDEO::VideoSourceFieldOrder::TOP_FIRST,
      KODI::VIDEO::VideoSourceFactOrigin::FRAME, KODI::VIDEO::VideoSourceFactOrigin::FRAME};
  picture.executionScanState = KODI::VIDEO::MakeProducerProgressiveVideoExecutionScanState();
  picture.sourceTemporalState =
      KODI::VIDEO::MakeVideoSourceTemporalState(24000, 1001, false, false, 2);
  picture.sourceDisplayGeometry =
      KODI::VIDEO::MakeVideoSourceDisplayGeometryState(4, 3, 1, 1, 16.0 / 9.0, true, 90);
  picture.stereoMode = "split_vertical";
  picture.pts = 12.5;

  const auto frame = CTestRenderManagerFlushAccess::MakeTransportFrame(picture);

  EXPECT_EQ(frame.identity.epoch, picture.identity.epoch);
  EXPECT_EQ(frame.identity.sequence, picture.identity.sequence);
  EXPECT_EQ(frame.identity.timelineGeneration, picture.identity.timelineGeneration);
  EXPECT_EQ(frame.sourcePacketSequence, picture.sourcePacketSequence);
  EXPECT_EQ(frame.handle, (RenderFrameHandle{4, 12}));
  EXPECT_EQ(frame.sourceColorState.classification, picture.sourceColorState.classification);
  EXPECT_EQ(frame.sourceCodedFormat.codec.value, "h264");
  EXPECT_EQ(frame.sourceScanState.scan, KODI::VIDEO::VideoSourceScanType::INTERLACED);
  EXPECT_EQ(frame.sourceScanState.fieldOrder, KODI::VIDEO::VideoSourceFieldOrder::TOP_FIRST);
  EXPECT_EQ(frame.executionScanState.scan, KODI::VIDEO::VideoSourceScanType::PROGRESSIVE);
  EXPECT_EQ(frame.executionScanState.fieldOrder, KODI::VIDEO::VideoSourceFieldOrder::UNKNOWN);
  EXPECT_EQ(frame.sourceTemporalState.nominalRate.rate, 24000);
  EXPECT_EQ(frame.sourceTemporalState.nominalRate.scale, 1001);
  EXPECT_EQ(frame.sourceTemporalState.frameRepeatPict, 2);
  EXPECT_EQ(frame.sourceDisplayGeometry.sampleAspectRatio.numerator, 4);
  EXPECT_EQ(frame.sourceDisplayGeometry.sampleAspectRatio.denominator, 3);
  EXPECT_EQ(frame.sourceDisplayGeometry.orientationDegrees, 90);
  EXPECT_EQ(frame.stereoMode, "split_vertical");
}

TEST(TestRenderManagerPresentationFrame, ReservedPresentationDoesNotFabricateFacts)
{
  const auto frame = CTestRenderManagerFlushAccess::Frame::ReservedPresentation();

  EXPECT_FALSE(frame.identity.IsPresentationAdmissible());
  EXPECT_TRUE(frame.handle.IsReservedPresentation());
  EXPECT_EQ(frame.sourcePacketSequence, 0U);
  EXPECT_EQ(frame.sourceScanState.scan, KODI::VIDEO::VideoSourceScanType::UNKNOWN);
  EXPECT_EQ(frame.executionScanState.scan, KODI::VIDEO::VideoSourceScanType::UNKNOWN);
  EXPECT_EQ(frame.sourceTemporalState.mode, KODI::VIDEO::VideoSourceTemporalMode::UNKNOWN);
  EXPECT_EQ(frame.sourceDisplayGeometry.orientationDegrees, 0);
  EXPECT_TRUE(frame.stereoMode.empty());
}

TEST(TestRenderManagerNativePresentationIssue,
     DefinitiveNonSubmissionLeavesFrontierAvailableForNewerTicket)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto frameA = CTestRenderManagerFlushAccess::MakeFrame(1, 10);
  const auto ticketA = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, frameA, 1);
  ASSERT_TRUE(ticketA.IsValid());
  CTestRenderManagerFlushAccess::SetCurrent(manager, frameA);
  const auto outputA = CTestRenderManagerFlushAccess::ExactIssueOutput(ticketA, 1, 0);
  ASSERT_TRUE(outputA.IsValid());
  const auto permitA = manager.ReserveVideoPresentationPermit(ticketA, outputA, 1001);
  ASSERT_TRUE(permitA);
  ASSERT_TRUE(manager.BeginVideoPresentationIssue(*permitA));
  manager.FinishVideoPresentationIssue(
      *permitA, VideoPresentationIssueResult::DEFINITIVELY_NOT_SUBMITTED, {});

  EXPECT_EQ(manager.GetVideoPresentationPermitState(*permitA),
            VideoPresentationPermitState::DEFINITIVELY_NOT_SUBMITTED);
  EXPECT_FALSE(manager.GetVideoPresentationPermitNativeAttempt(*permitA));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager));

  auto frameB = CTestRenderManagerFlushAccess::MakeFrame(2, 11);
  const auto ticketB = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, frameB, 2);
  ASSERT_TRUE(ticketB.IsValid());
  CTestRenderManagerFlushAccess::SetCurrent(manager, frameB);
  const auto outputB = CTestRenderManagerFlushAccess::ExactIssueOutput(ticketB, 2, 1);
  ASSERT_TRUE(outputB.IsValid());
  const auto permitB = manager.ReserveVideoPresentationPermit(ticketB, outputB, 1002);
  ASSERT_TRUE(permitB);
  ASSERT_TRUE(manager.BeginVideoPresentationIssue(*permitB));
  const VideoPresentationNativeAttemptIdentity attemptB{1, 1, 1, 2, 2};
  manager.FinishVideoPresentationIssue(*permitB, VideoPresentationIssueResult::ACCEPTED,
                                       attemptB);

  EXPECT_EQ(manager.GetVideoPresentationPermitState(*permitB),
            VideoPresentationPermitState::SUBMITTED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager),
            std::optional{ticketB});
  EXPECT_FALSE(manager.ObserveVideoPresentationFeedback(
      permitA->feedbackId, VideoPresentationFeedbackOutcome::PRESENTED));
  EXPECT_EQ(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager),
            std::optional{ticketB});

  // A later ticket allocation cannot authorize an older source in this same timeline.
  auto staleFrame = CTestRenderManagerFlushAccess::MakeFrame(3, 9);
  const auto staleTicket =
      CTestRenderManagerFlushAccess::AttachIssueTicket(manager, staleFrame, 3);
  ASSERT_TRUE(staleTicket.IsValid());
  CTestRenderManagerFlushAccess::SetCurrent(manager, staleFrame);
  const auto staleOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(staleTicket, 3, 2);
  const auto stalePermit = manager.ReserveVideoPresentationPermit(staleTicket, staleOutput, 1003);
  EXPECT_FALSE(stalePermit)
      << "once B crossed the native-submission frontier, older A cannot obtain a fresh permit";
  EXPECT_EQ(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager),
            std::optional{ticketB});
}

TEST(TestRenderManagerNativePresentationIssue,
     UncertainAttemptBlocksNewerTicketUntilExactAttemptFeedback)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto frameA = CTestRenderManagerFlushAccess::MakeFrame(1, 20);
  const auto ticketA = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, frameA, 1);
  ASSERT_TRUE(ticketA.IsValid());
  CTestRenderManagerFlushAccess::SetCurrent(manager, frameA);
  const auto outputA = CTestRenderManagerFlushAccess::ExactIssueOutput(ticketA, 1, 0);
  const auto permitA = manager.ReserveVideoPresentationPermit(ticketA, outputA, 2001);
  ASSERT_TRUE(permitA);
  ASSERT_TRUE(manager.BeginVideoPresentationIssue(*permitA));
  const VideoPresentationNativeAttemptIdentity attemptA{1, 1, 1, 1, 1};
  manager.FinishVideoPresentationIssue(*permitA, VideoPresentationIssueResult::UNCERTAIN,
                                       attemptA);
  ASSERT_EQ(manager.GetVideoPresentationPermitState(*permitA),
            VideoPresentationPermitState::UNCERTAIN_SUBMISSION);
  ASSERT_EQ(manager.GetVideoPresentationPermitNativeAttempt(*permitA),
            std::optional{attemptA});
  EXPECT_FALSE(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager));

  auto frameB = CTestRenderManagerFlushAccess::MakeFrame(2, 21);
  const auto ticketB = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, frameB, 2);
  ASSERT_TRUE(ticketB.IsValid());
  CTestRenderManagerFlushAccess::SetCurrent(manager, frameB);
  const auto outputB = CTestRenderManagerFlushAccess::ExactIssueOutput(ticketB, 2, 1);
  const auto permitB = manager.ReserveVideoPresentationPermit(ticketB, outputB, 2002);
  ASSERT_TRUE(permitB);
  EXPECT_FALSE(manager.BeginVideoPresentationIssue(*permitB));
  EXPECT_EQ(manager.GetVideoPresentationPermitState(*permitB),
            VideoPresentationPermitState::RESERVED);
  EXPECT_FALSE(manager.GetVideoPresentationPermitNativeAttempt(*permitB));
  EXPECT_FALSE(manager.ObserveVideoPresentationFeedback(
      permitA->feedbackId + 100, VideoPresentationFeedbackOutcome::DISCARDED));
  EXPECT_EQ(manager.GetVideoPresentationPermitState(*permitA),
            VideoPresentationPermitState::UNCERTAIN_SUBMISSION)
      << "without authoritative resolution, A remains the explicit issue barrier";
  EXPECT_FALSE(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager));

  EXPECT_TRUE(manager.ObserveVideoPresentationFeedback(
      permitA->feedbackId, VideoPresentationFeedbackOutcome::DISCARDED));
  EXPECT_EQ(manager.GetVideoPresentationPermitState(*permitA), VideoPresentationPermitState::TERMINAL);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager),
            std::optional{ticketA});
  ASSERT_TRUE(manager.BeginVideoPresentationIssue(*permitB));
  const VideoPresentationNativeAttemptIdentity attemptB{1, 1, 1, 2, 2};
  manager.FinishVideoPresentationIssue(*permitB, VideoPresentationIssueResult::ACCEPTED,
                                       attemptB);
  EXPECT_EQ(manager.GetVideoPresentationPermitState(*permitB),
            VideoPresentationPermitState::SUBMITTED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager),
            std::optional{ticketB});
  EXPECT_FALSE(manager.ObserveVideoPresentationFeedback(
      permitA->feedbackId, VideoPresentationFeedbackOutcome::PRESENTED));
  EXPECT_EQ(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager),
            std::optional{ticketB});
}

TEST(TestRenderManagerNativePresentationIssue,
     ExactCurrentTicketCanBeExplicitlyReReservedForRepaint)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 30);
  const auto ticket = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, frame, 1);
  ASSERT_TRUE(ticket.IsValid());
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  const auto outputA = CTestRenderManagerFlushAccess::ExactIssueOutput(ticket, 1, 0);
  const auto permitA = manager.ReserveVideoPresentationPermit(ticket, outputA, 3001);
  ASSERT_TRUE(permitA);
  ASSERT_TRUE(manager.BeginVideoPresentationIssue(*permitA));
  const VideoPresentationNativeAttemptIdentity attemptA{1, 1, 1, 1, 1};
  manager.FinishVideoPresentationIssue(*permitA, VideoPresentationIssueResult::ACCEPTED,
                                       attemptA);
  ASSERT_TRUE(manager.ObserveVideoPresentationFeedback(
      permitA->feedbackId, VideoPresentationFeedbackOutcome::PRESENTED));
  EXPECT_EQ(manager.GetVideoPresentationPermitState(*permitA),
            VideoPresentationPermitState::TERMINAL);

  // A fresh output publication and permit are explicitly reserved against the same exact
  // scheduler-current ticket, which is the existing pause/repaint allowance.
  const auto outputRepaint = CTestRenderManagerFlushAccess::ExactIssueOutput(ticket, 2, 1);
  const auto repaintPermit = manager.ReserveVideoPresentationPermit(ticket, outputRepaint, 3002);
  ASSERT_TRUE(repaintPermit);
  EXPECT_NE(repaintPermit->identity, permitA->identity);
  ASSERT_TRUE(manager.BeginVideoPresentationIssue(*repaintPermit));
  const VideoPresentationNativeAttemptIdentity repaintAttempt{1, 1, 1, 2, 2};
  manager.FinishVideoPresentationIssue(*repaintPermit, VideoPresentationIssueResult::ACCEPTED,
                                       repaintAttempt);
  EXPECT_EQ(manager.GetVideoPresentationPermitState(*repaintPermit),
            VideoPresentationPermitState::SUBMITTED);
  EXPECT_EQ(manager.GetVideoPresentationPermitNativeAttempt(*repaintPermit),
            std::optional{repaintAttempt});
  EXPECT_EQ(CTestRenderManagerFlushAccess::NativeSubmissionFrontier(manager),
            std::optional{ticket});

  // Reusing the consumed permit is not the repaint authority; it cannot issue again.
  EXPECT_FALSE(manager.BeginVideoPresentationIssue(*permitA));
  EXPECT_EQ(manager.GetVideoPresentationPermitNativeAttempt(*repaintPermit),
            std::optional{repaintAttempt});
}

TEST(TestRenderManagerPresentationInfo, CopiesCurrentTransportAndJoinsPublishedCapabilities)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.SetPresentationGeometry({0, 0, 1920, 1080}, {0, 0, 1080, 1920},
                                   {0, 0, 1920, 1080}, 90);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  CTestRenderManagerFlushAccess::ObserveInitialSemanticGeometry(manager, renderer);
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);

  KODI::VIDEO::RendererPresentationCapabilities capabilities;
  capabilities.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  capabilities.activeRenderMethod = 17;
  capabilities.scalingMethods.emplace();
  capabilities.scalingMethods->set(VS_SCALINGMETHOD_LINEAR);
  CTestRenderManagerFlushAccess::PublishRendererCapabilities(manager, capabilities);

  KODI::VIDEO::RendererColorCapabilities color;
  color.pqToneMapping = true;
  KODI::VIDEO::VideoColorPolicySnapshots snapshots;
  snapshots.renderer = color;
  const auto publishedColor =
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);
  ASSERT_NE(publishedColor.renderer.generation, 0U);

  auto policy = CTestRenderManagerFlushAccess::OutputPolicy();
  policy.rendererGeneration = publishedColor.renderer.generation;
  auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 42, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  frame.sourceCodedFormat.codec = {
      "av1", KODI::VIDEO::VideoSourceFactAvailability::KNOWN,
      KODI::VIDEO::VideoSourceFactOrigin::CODEC};
  frame.colorPolicy.peakDetectionEligible = true;
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  const auto info = manager.GetVideoPresentationInfo();
  EXPECT_TRUE(info.IsCurrent());
  EXPECT_EQ(info.identity.sequence, frame.identity.sequence);
  EXPECT_EQ(info.sourcePacketSequence, frame.sourcePacketSequence);
  EXPECT_EQ(info.handle, frame.handle);
  EXPECT_EQ(info.source.coded.codec.value, "av1");
  ASSERT_TRUE(info.geometry.has_value());
  EXPECT_EQ(info.geometry->orientation, 90U);
  EXPECT_EQ(info.scale.relationship, KODI::VIDEO::VideoScaleRelationship::ONE_TO_ONE);
  ASSERT_TRUE(info.rendererCapabilities.activeRenderMethod.has_value());
  EXPECT_EQ(*info.rendererCapabilities.activeRenderMethod, 17);
  ASSERT_TRUE(info.rendererCapabilities.colorCapabilities.has_value());
  EXPECT_EQ(info.rendererCapabilities.colorCapabilities->generation,
            publishedColor.renderer.generation);
  EXPECT_TRUE(info.rendererCapabilities.colorCapabilities->pqToneMapping);
  EXPECT_TRUE(info.colorPolicy.peakDetectionEligible);

  CTestRenderManagerFlushAccess::SetActiveRenderMethod(manager, 23);
  const auto updatedInfo = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(updatedInfo.rendererCapabilities.activeRenderMethod.has_value());
  EXPECT_EQ(*updatedInfo.rendererCapabilities.activeRenderMethod, 17);
  EXPECT_EQ(updatedInfo.rendererCapabilities.rendererExecutionGeneration,
            info.rendererCapabilities.rendererExecutionGeneration);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerPresentationInfo, MismatchedColorGenerationRemainsUnknown)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.SetPresentationGeometry({0, 0, 1920, 1080}, {0, 0, 1920, 1080},
                                   {0, 0, 1920, 1080}, 0);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);

  KODI::VIDEO::RendererColorCapabilities color;
  KODI::VIDEO::VideoColorPolicySnapshots snapshots;
  snapshots.renderer = color;
  const auto publishedColor =
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);
  ASSERT_NE(publishedColor.renderer.generation, 0U);

  auto policy = CTestRenderManagerFlushAccess::OutputPolicy();
  policy.rendererGeneration = publishedColor.renderer.generation + 1;
  CTestRenderManagerFlushAccess::SetCurrent(
      manager, CTestRenderManagerFlushAccess::MakeFrame(
                   1, 43, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
                   CRenderManager::PresentationRequestType::NORMAL,
                   CTestRenderManagerFlushAccess::SourceState(), policy));

  const auto info = manager.GetVideoPresentationInfo();
  EXPECT_TRUE(info.IsCurrent());
  EXPECT_FALSE(info.rendererCapabilities.colorCapabilities.has_value());

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerPresentationInfo, StaleRendererCapabilitiesDoNotCarryActiveMethod)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.SetPresentationGeometry({0, 0, 1920, 1080}, {0, 0, 1920, 1080},
                                   {0, 0, 1920, 1080}, 0);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);

  KODI::VIDEO::RendererPresentationCapabilities stale;
  stale.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager) + 1;
  stale.scalingMethods.emplace();
  CTestRenderManagerFlushAccess::PublishRendererCapabilities(manager, stale);
  CTestRenderManagerFlushAccess::SetActiveRenderMethod(manager, 31);
  CTestRenderManagerFlushAccess::SetCurrent(
      manager, CTestRenderManagerFlushAccess::MakeFrame(1, 44));

  const auto info = manager.GetVideoPresentationInfo();
  EXPECT_FALSE(info.rendererCapabilities.activeRenderMethod.has_value());
  EXPECT_FALSE(info.rendererCapabilities.Supports(VS_SCALINGMETHOD_LINEAR).has_value());

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerPreparationSnapshot, QueuedTicketGetsExactSourceGeometryWithoutCurrentMutation)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.SetPresentationGeometry({0, 0, 1280, 720}, {0, 0, 1920, 1080},
                                   {0, 0, 1920, 1080}, 0);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  CTestRenderManagerFlushAccess::ObserveInitialSemanticGeometry(manager, renderer);
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);
  RendererPresentationCapabilities capabilities;
  capabilities.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  CTestRenderManagerFlushAccess::PublishRendererCapabilities(manager, capabilities);

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 41);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  auto queued = CTestRenderManagerFlushAccess::MakeFrame(2, 42);
  queued.sourceColorState.layout.decodedWidth = 1280;
  queued.sourceColorState.layout.decodedHeight = 720;
  queued.sourceColorState.layout.visibleWidth = 1280;
  queued.sourceColorState.layout.visibleHeight = 720;
  queued.sourceColorState.layout.codedWidth = 1280;
  queued.sourceColorState.layout.codedHeight = 720;
  queued.sourceDisplayGeometry.sampleAspectRatio = {1, 1, VideoSourceFactOrigin::STREAM};
  queued.sourceDisplayGeometry.streamDisplayAspect = 16.0 / 9.0;
  queued.sourceDisplayGeometry.streamDisplayAspectOrigin = VideoSourceFactOrigin::STREAM;
  queued.sourceDisplayGeometry.orientationOrigin = VideoSourceFactOrigin::STREAM;
  queued.sourcePacketSequence = 4200;
  auto ticket = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, queued, 1);
  ticket.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  queued.workTicket = ticket;
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);

  EXPECT_TRUE(ticket.IsValid());
  EXPECT_EQ(manager.GetVideoPresentationWorkTicketState(ticket),
            VideoPresentationWorkTicketState::VALID);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SemanticGeometry(manager));

  const auto beforeCurrent = CTestRenderManagerFlushAccess::Current(manager);
  const auto snapshot = manager.GetVideoPresentationPreparationSnapshot(ticket);
  if (!snapshot)
  {
    ADD_FAILURE() << "Queued preparation snapshot rejected; renderer execution generation="
                  << CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager)
                  << " ticket generation=" << ticket.rendererExecutionGeneration;
    EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
    return;
  }
  ASSERT_TRUE(snapshot->IsValid());
  EXPECT_EQ(snapshot->workTicket, ticket);
  EXPECT_EQ(snapshot->geometry.frame, queued.identity);
  EXPECT_EQ(snapshot->geometry.source.frame, queued.identity);
  EXPECT_EQ(snapshot->geometry.source.layout.decodedWidth, 1280U);
  EXPECT_EQ(snapshot->geometry.source.layout.visibleHeight, 720U);
  EXPECT_EQ(snapshot->geometry.semantic.identity,
            CTestRenderManagerFlushAccess::SemanticGeometry(manager)->identity);
  EXPECT_TRUE(manager.ValidateVideoPresentationPreparationSnapshot(*snapshot));
  EXPECT_EQ(CTestRenderManagerFlushAccess::Current(manager).handle, beforeCurrent.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::Current(manager).identity, beforeCurrent.identity);

  auto wrongRendererGeneration = ticket;
  ++wrongRendererGeneration.rendererExecutionGeneration;
  EXPECT_FALSE(manager.GetVideoPresentationPreparationSnapshot(wrongRendererGeneration));

  CTestRenderManagerFlushAccess::SetCurrent(manager, queued);
  EXPECT_TRUE(manager.ValidateVideoPresentationPreparationSnapshot(*snapshot))
      << "authentic selection preserves matching preparation facts for adoption";

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerPreparationSnapshot, RejectsSemanticAndTimelineRevocation)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.SetPresentationGeometry({0, 0, 1920, 1080}, {0, 0, 1920, 1080},
                                   {0, 0, 1920, 1080}, 0);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  CTestRenderManagerFlushAccess::ObserveInitialSemanticGeometry(manager, renderer);
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);
  RendererPresentationCapabilities capabilities;
  capabilities.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  CTestRenderManagerFlushAccess::PublishRendererCapabilities(manager, capabilities);

  auto queued = CTestRenderManagerFlushAccess::MakeFrame(2, 43);
  queued.sourceDisplayGeometry.sampleAspectRatio = {1, 1, VideoSourceFactOrigin::STREAM};
  queued.sourceDisplayGeometry.streamDisplayAspect = 16.0 / 9.0;
  queued.sourceDisplayGeometry.streamDisplayAspectOrigin = VideoSourceFactOrigin::STREAM;
  queued.sourceDisplayGeometry.orientationOrigin = VideoSourceFactOrigin::STREAM;
  auto ticket = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, queued, 1);
  ticket.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  queued.workTicket = ticket;
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  const auto snapshot = manager.GetVideoPresentationPreparationSnapshot(ticket);
  if (!snapshot)
  {
    ADD_FAILURE() << "Queued preparation snapshot rejected";
    EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
    return;
  }

  renderer.SetPresentationGeometry({0, 0, 1920, 1080}, {0, 0, 1080, 1920},
                                   {0, 0, 1920, 1080}, 90);
  CTestRenderManagerFlushAccess::ObserveInitialSemanticGeometry(manager, renderer);
  EXPECT_FALSE(manager.ValidateVideoPresentationPreparationSnapshot(*snapshot));

  const auto refreshed = manager.GetVideoPresentationPreparationSnapshot(ticket);
  ASSERT_TRUE(refreshed);
  clock.SetTimelineGeneration(2);
  EXPECT_FALSE(manager.ValidateVideoPresentationPreparationSnapshot(*refreshed));
  EXPECT_FALSE(manager.GetVideoPresentationPreparationSnapshot(ticket));

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerPreparationSnapshot, SlotSupersessionRevokesThePriorSnapshot)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.SetPresentationGeometry({0, 0, 1920, 1080}, {0, 0, 1920, 1080},
                                   {0, 0, 1920, 1080}, 0);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  CTestRenderManagerFlushAccess::ObserveInitialSemanticGeometry(manager, renderer);
  CTestRenderManagerFlushAccess::SetConfigured(manager, true);
  RendererPresentationCapabilities capabilities;
  capabilities.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  CTestRenderManagerFlushAccess::PublishRendererCapabilities(manager, capabilities);

  auto oldFrame = CTestRenderManagerFlushAccess::MakeFrame(2, 44);
  oldFrame.sourceDisplayGeometry.sampleAspectRatio = {1, 1, VideoSourceFactOrigin::STREAM};
  oldFrame.sourceDisplayGeometry.streamDisplayAspect = 16.0 / 9.0;
  oldFrame.sourceDisplayGeometry.streamDisplayAspectOrigin = VideoSourceFactOrigin::STREAM;
  oldFrame.sourceDisplayGeometry.orientationOrigin = VideoSourceFactOrigin::STREAM;
  auto oldTicket = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, oldFrame, 1);
  oldTicket.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  oldFrame.workTicket = oldTicket;
  CTestRenderManagerFlushAccess::SetQueued(manager, oldFrame);
  const auto oldSnapshot = manager.GetVideoPresentationPreparationSnapshot(oldTicket);
  ASSERT_TRUE(oldSnapshot);

  auto replacement = CTestRenderManagerFlushAccess::MakeFrame(2, 45);
  replacement.sourceDisplayGeometry.sampleAspectRatio = {1, 1, VideoSourceFactOrigin::STREAM};
  replacement.sourceDisplayGeometry.streamDisplayAspect = 16.0 / 9.0;
  replacement.sourceDisplayGeometry.streamDisplayAspectOrigin = VideoSourceFactOrigin::STREAM;
  replacement.sourceDisplayGeometry.orientationOrigin = VideoSourceFactOrigin::STREAM;
  auto replacementTicket =
      CTestRenderManagerFlushAccess::AttachIssueTicket(manager, replacement, 2);
  replacementTicket.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  replacement.workTicket = replacementTicket;
  CTestRenderManagerFlushAccess::SetQueued(manager, replacement);

  EXPECT_FALSE(manager.ValidateVideoPresentationPreparationSnapshot(*oldSnapshot));
  EXPECT_TRUE(manager.GetVideoPresentationPreparationSnapshot(replacementTicket));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerConfigure, PostCapabilityQueryRevalidationRejectsStaleTransaction)
{
  // Scoped: a process-thread mark left on the global messenger leaks into later tests.
  CScopedProcessThreadMessenger processThreadMessenger;
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);

  ASSERT_TRUE(CServiceBroker::GetAppMessenger()->IsProcessThread());

  VideoPicture picture;
  CTestRenderManagerFlushAccess::PrepareRenderThreadConfigurationForTest(
      manager, picture, 24.0F, 0, 3);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::ConfigurationStillCurrent(manager));
  ASSERT_FALSE(
      CTestRenderManagerFlushAccess::HasPublishedRenderer(manager));
  ASSERT_FALSE(
      CTestRenderManagerFlushAccess::
          HasPublishedRendererCapabilities(manager));

  bool capabilityQueryEntered{false};
  bool transactionWasCurrentInsideQuery{false};
  bool candidateDestroyed{false};

  g_a3bPostQueryCapabilityObserver =
      [&]
      {
        capabilityQueryEntered = true;

        transactionWasCurrentInsideQuery =
            CTestRenderManagerFlushAccess::
                ConfigurationStillCurrent(manager);

        CTestRenderManagerFlushAccess::
            SetConfigurationTransactionState(manager, false);
      };

  g_a3bPostQueryRendererDestructionObserver =
      [&] { candidateDestroyed = true; };

  CScopedA3bPostQueryRendererFactory factory;

  const uint64_t generationBefore =
      CTestRenderManagerFlushAccess::
          RendererExecutionGeneration(manager);

  const bool configured =
      CTestRenderManagerFlushAccess::
          RunRenderThreadConfigure(manager);

  EXPECT_FALSE(configured);

  EXPECT_TRUE(capabilityQueryEntered);
  EXPECT_TRUE(transactionWasCurrentInsideQuery);

  EXPECT_GT(
      CTestRenderManagerFlushAccess::
          RendererExecutionGeneration(manager),
      generationBefore);

  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::
          ConfigurationStillCurrent(manager));

  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::
          HasPublishedRenderer(manager));

  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::
          HasPublishedRendererCapabilities(manager));

  EXPECT_TRUE(candidateDestroyed);
}

KODI::VIDEO::VideoColorPolicyResult AuthoritativeOutputPolicy(
    CRenderManager& manager,
    KODI::VIDEO::OutputEncoding encoding,
    float guiReferenceWhiteNits)
{
  using namespace KODI::VIDEO;

  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery.status =
      DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.outputEnvironment.rangeStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = guiReferenceWhiteNits;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;

  const auto published =
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);

  auto policy = CTestRenderManagerFlushAccess::OutputPolicy(encoding);
  policy.rendererGeneration = published.renderer.generation;
  policy.displayGeneration = published.display.generation;
  policy.settingsGeneration = published.settings.generation;
  policy.outputEnvironment = published.outputEnvironment;
  return policy;
}

CTestRenderManagerFlushAccess::Frame AuthorizeCurrentOutputForRevocationTest(
    CRenderManager& manager, uint64_t generation)
{
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, generation, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, frame, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  return frame;
}

struct Stage4APublications
{
  KODI::VIDEO::OutputSurfacePreparationPublication surface;
  KODI::VIDEO::OutputImageDescriptionPreparationPublication metadata;
  KODI::VIDEO::VideoRenderTargetPreparationPublication target;
  KODI::VIDEO::GuiCompositePreparationPublication gui;
};

struct Stage6ProducerSnapshots
{
  KODI::VIDEO::OutputSurfacePreparationProducerSnapshot surface;
  KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot target;
  KODI::VIDEO::GuiCompositePreparationProducerSnapshot gui;
};

Stage6ProducerSnapshots MakeStage6ProducerSnapshots()
{
  using namespace KODI::VIDEO;
  return {{11,
           {OutputPreparationAvailability::AVAILABLE, OutputSurfaceEncoding::PQ, 10,
            OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED}},
          {21,
           {OutputPreparationAvailability::AVAILABLE, 7, OutputEncoding::PQ_BT2020,
            OutputColorRange::FULL, 1920, 1080, VideoRenderTargetFormat::RGBA16_FLOAT,
            OutputPreparationSupport::UNSUPPORTED}},
          {31,
           {OutputPreparationAvailability::AVAILABLE, GuiCompositeEncoding::SDR_IN_PQ, 203.0F,
            OutputColorRange::FULL, OutputPreparationSupport::UNSUPPORTED}}};
}

Stage6ProducerSnapshots MakeNativeSdrProducerSnapshots()
{
  auto snapshots = MakeStage6ProducerSnapshots();
  snapshots.surface.facts.encoding = KODI::VIDEO::OutputSurfaceEncoding::SDR;
  snapshots.surface.facts.channelDepth = 8;
  snapshots.target.facts.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  snapshots.gui.facts.encoding = KODI::VIDEO::GuiCompositeEncoding::SDR_DIRECT;
  return snapshots;
}

Stage4APublications MakeStage4APublications(
    const CTestRenderManagerFlushAccess::Frame& frame)
{
  using namespace KODI::VIDEO;
  return {{1,
           OutputPreparationAvailability::AVAILABLE,
           OutputSurfaceEncoding::PQ,
           10,
           OutputColorRange::FULL,
           OutputPreparationSupport::UNSUPPORTED},
          {1,
           OutputPreparationAvailability::AVAILABLE,
           OutputSurfaceEncoding::PQ,
           OutputColorPrimaries::BT2020,
           OutputColorTransfer::PQ,
           OutputColorRange::FULL,
           OutputPreparationSupport::SUPPORTED,
           OutputPreparationSupport::UNSUPPORTED,
           15},
          {1,
           OutputPreparationAvailability::AVAILABLE,
           frame.identity,
           frame.handle,
           frame.colorPolicy.rendererGeneration,
           7,
           OutputEncoding::PQ_BT2020,
           OutputColorRange::FULL,
           1920,
           1080,
           VideoRenderTargetFormat::RGBA16_FLOAT,
           OutputPreparationSupport::UNSUPPORTED},
          {1,
           OutputPreparationAvailability::AVAILABLE,
           GuiCompositeEncoding::SDR_IN_PQ,
           203.0F,
           OutputColorRange::FULL,
           OutputPreparationSupport::UNSUPPORTED}};
}

CTestRenderManagerFlushAccess::Frame ConfigureStage4ACurrent(CRenderManager& manager,
                                                             uint64_t sequence = 801)
{
  using namespace KODI::VIDEO;

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;

  const auto published =
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);

  auto policy = CTestRenderManagerFlushAccess::QualifiedOutputPolicy();
  policy.rendererGeneration = published.renderer.generation;
  policy.displayGeneration = published.display.generation;
  policy.settingsGeneration = published.settings.generation;
  policy.outputEnvironment = published.outputEnvironment;

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, sequence, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  return frame;
}

KODI::VIDEO::OutputPreparationPublicationResult PublishStage4AComponent(
    CRenderManager& manager, const Stage4APublications& publications, int component)
{
  switch (component)
  {
    case 0:
      return manager.PublishOutputSurfacePreparation(publications.surface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    case 1:
      return manager.PublishOutputImageDescriptionPreparation(publications.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    case 2:
      return manager.PublishVideoRenderTargetPreparation(publications.target, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    default:
      return manager.PublishGuiCompositePreparation(publications.gui, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  }
}

namespace
{
class CRecordingOutputImageDescriptionPreparationPlatform final
  : public KODI::VIDEO::IOutputImageDescriptionPreparationPlatform
{
public:
  void SetCommitter(
      std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationCommitter> committer) override
  {
    m_committer = std::move(committer);
  }

  KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus Submit(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command) override
  {
    commands.push_back(command);
    return KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus::ACCEPTED;
  }

  size_t ProcessEvents(size_t) override { return 0; }

  KODI::VIDEO::OutputImageDescriptionPreparationLivenessSnapshot GetLivenessSnapshot(
      std::chrono::steady_clock::time_point,
      const KODI::VIDEO::OutputImageDescriptionPreparationLivenessThresholds&) const override
  {
    return liveness;
  }

  std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationCommitter> m_committer;
  std::vector<KODI::VIDEO::OutputImageDescriptionPreparationCommand> commands;
  KODI::VIDEO::OutputImageDescriptionPreparationLivenessSnapshot liveness;
};

void ExpectOwnershipContainment(CRenderManager& manager)
{
  EXPECT_TRUE(CTestRenderManagerFlushAccess::OwnershipInvariantFailed(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AdmissionOpen(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::Lifecycle(manager),
            KODI::VIDEO::PresentationLifecycleState::RECONFIGURING);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasReusableSlot(manager));
  EXPECT_FALSE(manager.ReservePresentation({1, 9000, 1}).has_value());
}
} // unnamed namespace

static RendererFlushSlotDisposition MakeFlushSlot(
    int index,
    uint64_t generation,
    bool bufferPreserved,
    bool texturePreserved,
    bool mappingPreserved,
    RendererReleaseStatus releaseStatus,
    bool asynchronousRetirementAccepted = false)
{
  RendererFlushSlotDisposition disposition;
  disposition.index = index;
  disposition.generation = generation;
  disposition.bufferPreserved = bufferPreserved;
  disposition.texturePreserved = texturePreserved;
  disposition.mappingPreserved = mappingPreserved;
  disposition.releaseStatus = releaseStatus;
  disposition.asynchronousRetirementAccepted =
      asynchronousRetirementAccepted;
  return disposition;
}

TEST(TestRenderManagerOwnershipTransaction,
     RetiringLifetimeCannotRegainPresentationAuthority)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 901);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::RetiringCanRegainPresentationAuthority(manager, frame));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
}

TEST(TestRenderManagerOwnershipTransaction, RetirementEntryRecordsCause)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 902);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetireModelFrame(manager, frame));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::RetirementReason(manager, frame.handle.index),
      CTestRenderManagerFlushAccess::SupersededRetirementReason());
}

TEST(TestRenderManagerOwnershipTransaction, DuplicateRetirementPreservesOriginalCause)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 903);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetireModelFrame(manager, frame));
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::RetirementReason(manager, frame.handle.index),
      CTestRenderManagerFlushAccess::SupersededRetirementReason());

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::RetireModelFrameForShutdown(manager, frame));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::RetirementReason(manager, frame.handle.index),
      CTestRenderManagerFlushAccess::SupersededRetirementReason());
  EXPECT_NE(
      CTestRenderManagerFlushAccess::RetirementReason(manager, frame.handle.index),
      CTestRenderManagerFlushAccess::ShutdownRetirementReason());
}

TEST(TestRenderManagerOwnershipTransaction,
     DuplicateExactRetirementNotifiesRendererOnce)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 905);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::RetireModelFrame(manager, frame));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::RetireModelFrameForShutdown(manager, frame));

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::RetirementNotificationPending(
          manager, frame.handle));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);
  EXPECT_EQ(
      renderer.retirementNotifications[0].reason,
      RendererRetirementReason::PRESENTATION_SUPERSEDED);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::RetirementNotificationPending(
          manager, frame.handle));

  // Repeating retirement after renderer acknowledgement must remain a no-op:
  // preserve the original record and do not re-arm notification.
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::RetireModelFrameForShutdown(manager, frame));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::RetirementNotificationPending(
          manager, frame.handle));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::RetirementReason(
          manager, frame.handle.index),
      CTestRenderManagerFlushAccess::SupersededRetirementReason());
}

TEST(TestRenderManagerOwnershipTransaction,
     BackendHandleMismatchCannotFreeRetiringGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 908);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  const RenderFrameHandle mismatchedBackend{1, 909};
  CTestRenderManagerFlushAccess::SetBackendHandle(
      manager, frame.handle.index, mismatchedBackend);

  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::CompleteModelFrame(manager, frame));

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::BackendHandle(
          manager, frame.handle.index),
      mismatchedBackend);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::Retiring(manager, frame.handle)
          .has_value());
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::IsFree(
          manager, frame.handle.index));

  // Restoring the exact physical identity permits the same retirement record
  // to complete normally.
  CTestRenderManagerFlushAccess::SetBackendHandle(
      manager, frame.handle.index, frame.handle);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::CompleteModelFrame(manager, frame));
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(
          manager, frame.handle.index));
}

TEST(TestRenderManagerOwnershipTransaction,
     OldCompletionCannotReleaseReusedGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto oldFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 906);
  CTestRenderManagerFlushAccess::SetQueued(manager, oldFrame);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::RetireModelFrame(manager, oldFrame));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::CompleteModelFrame(manager, oldFrame));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, oldFrame.handle.index));

  const auto newFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 907);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::ReserveModelFrame(manager, newFrame));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::QueueModelFrame(manager, newFrame));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::IsQueued(manager, newFrame.handle));

  // A duplicate completion for the old generation must fail exact transition
  // validation and leave the newer lifetime completely untouched.
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::CompleteModelFrame(manager, oldFrame));

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsQueued(manager, newFrame.handle));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::IsFree(manager, newFrame.handle.index));

  // The newer generation remains independently retireable.
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::RetireModelFrame(manager, newFrame));
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, newFrame.handle));
}

TEST(TestRenderManagerOwnershipTransaction, PhysicalCompletionClearsRetirementCause)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 904);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetireModelFrame(manager, frame));
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::RetirementReason(manager, frame.handle.index),
      CTestRenderManagerFlushAccess::SupersededRetirementReason());

  ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteModelFrame(manager, frame));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::RetirementReason(manager, frame.handle.index),
      CTestRenderManagerFlushAccess::NoRetirementReason());
}

TEST(TestRenderManagerOwnershipTransaction, RandomizedRegistryMatchesReferenceModel)
{
  constexpr int POOL_SIZE = 6;
  constexpr int OPERATIONS = 10000;

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, POOL_SIZE);

  struct ReferenceModel
  {
    std::vector<int> states;
    std::deque<RenderFrameHandle> queued;
    RenderFrameHandle current{RenderFrameHandle::ReservedPresentation()};
    RenderFrameHandle past;
  };

  ReferenceModel model;
  model.states.assign(POOL_SIZE, CTestRenderManagerFlushAccess::FreeState());
  model.states[0] = CTestRenderManagerFlushAccess::UnavailableState();

  std::array<uint64_t, POOL_SIZE> generations{};
  std::array<std::optional<CTestRenderManagerFlushAccess::Frame>, POOL_SIZE> frames{};

  const auto eraseQueued = [&model](const RenderFrameHandle& handle)
  {
    const auto found = std::find(model.queued.begin(), model.queued.end(), handle);
    if (found != model.queued.end())
      model.queued.erase(found);
  };

  const auto commitModel = [&](int index, int next)
  {
    ASSERT_TRUE(frames[index].has_value());
    const RenderFrameHandle handle = frames[index]->handle;
    eraseQueued(handle);
    model.states[index] = next;

    if (next == CTestRenderManagerFlushAccess::QueuedState())
    {
      const double pts = frames[index]->pts;
      const auto insertion = std::find_if(
          model.queued.begin(), model.queued.end(), [&](const RenderFrameHandle& queuedHandle) {
            return pts < frames[queuedHandle.index]->pts;
          });
      model.queued.insert(insertion, handle);
    }
    else if (next == CTestRenderManagerFlushAccess::CurrentState())
      model.current = handle;
    else if (next == CTestRenderManagerFlushAccess::PastState())
      model.past = handle;

    if (next != CTestRenderManagerFlushAccess::CurrentState() && model.current == handle)
      model.current = RenderFrameHandle::ReservedPresentation();
    if (next != CTestRenderManagerFlushAccess::PastState() && model.past == handle)
      model.past = {};

    if (next == CTestRenderManagerFlushAccess::FreeState())
      frames[index].reset();
  };

  const auto compare = [&]()
  {
    const auto production = CTestRenderManagerFlushAccess::OwnershipSnapshot(manager);
    EXPECT_EQ(production.states, model.states);
    EXPECT_EQ(production.queued,
              std::vector<RenderFrameHandle>(model.queued.begin(), model.queued.end()));
    EXPECT_EQ(production.current, model.current);
    EXPECT_EQ(production.past, model.past);
    EXPECT_TRUE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
        manager, "randomized ownership transaction"));
  };

  std::mt19937_64 random(0xA02A02A02ULL);

  for (int operation = 0; operation < OPERATIONS; ++operation)
  {
    std::vector<int> freeSlots;
    std::vector<int> submittingSlots;
    std::vector<int> retiringSlots;
    std::vector<int> logicalOwners;

    for (int index = 1; index < POOL_SIZE; ++index)
    {
      const int state = model.states[index];
      if (state == CTestRenderManagerFlushAccess::FreeState())
        freeSlots.push_back(index);
      else if (state == CTestRenderManagerFlushAccess::SubmittingState())
        submittingSlots.push_back(index);
      else if (state == CTestRenderManagerFlushAccess::RetiringState())
        retiringSlots.push_back(index);

      if (state == CTestRenderManagerFlushAccess::QueuedState() ||
          state == CTestRenderManagerFlushAccess::CurrentState() ||
          state == CTestRenderManagerFlushAccess::PastState())
        logicalOwners.push_back(index);
    }

    std::vector<int> actions;
    if (!freeSlots.empty())
      actions.push_back(0);
    if (!submittingSlots.empty())
      actions.push_back(1);
    if (!model.queued.empty())
      actions.push_back(2);
    if (!retiringSlots.empty())
      actions.push_back(3);
    if (!logicalOwners.empty())
      actions.push_back(4);

    ASSERT_FALSE(actions.empty());
    const int action = actions[random() % actions.size()];

    if (action == 0)
    {
      const int index = freeSlots[random() % freeSlots.size()];
      frames[index] = CTestRenderManagerFlushAccess::MakeFrame(
          index, ++generations[index], static_cast<double>(operation));
      ASSERT_TRUE(CTestRenderManagerFlushAccess::ReserveModelFrame(manager, *frames[index]));
      commitModel(index, CTestRenderManagerFlushAccess::SubmittingState());
    }
    else if (action == 1)
    {
      const int index = submittingSlots[random() % submittingSlots.size()];
      ASSERT_TRUE(CTestRenderManagerFlushAccess::QueueModelFrame(manager, *frames[index]));
      commitModel(index, CTestRenderManagerFlushAccess::QueuedState());
    }
    else if (action == 2)
    {
      const int selectedIndex = model.queued.front().index;

      if (model.current.HasGeneration() && !model.past.HasGeneration() && (random() & 1U))
      {
        const int currentIndex = model.current.index;
        ASSERT_TRUE(CTestRenderManagerFlushAccess::RetainModelCurrent(
            manager, *frames[currentIndex], *frames[selectedIndex]));
        commitModel(currentIndex, CTestRenderManagerFlushAccess::PastState());
        commitModel(selectedIndex, CTestRenderManagerFlushAccess::CurrentState());
      }
      else if ((random() % 3U) == 0U)
      {
        const int previousPastIndex = model.past.HasGeneration() ? model.past.index : -1;
        const auto previousPast =
            previousPastIndex >= 0 ? *frames[previousPastIndex]
                                   : CTestRenderManagerFlushAccess::Frame::ReservedPresentation();
        ASSERT_TRUE(CTestRenderManagerFlushAccess::RetainModelSkipped(
            manager, previousPast, *frames[selectedIndex]));
        if (previousPastIndex >= 0)
          commitModel(previousPastIndex, CTestRenderManagerFlushAccess::RetiringState());
        commitModel(selectedIndex, CTestRenderManagerFlushAccess::PastState());
      }
      else
      {
        const int currentIndex = model.current.HasGeneration() ? model.current.index : -1;
        const auto current =
            currentIndex >= 0 ? *frames[currentIndex]
                              : CTestRenderManagerFlushAccess::Frame::ReservedPresentation();
        ASSERT_TRUE(CTestRenderManagerFlushAccess::ReplaceModelCurrent(
            manager, current, *frames[selectedIndex]));
        if (currentIndex >= 0)
          commitModel(currentIndex, CTestRenderManagerFlushAccess::RetiringState());
        commitModel(selectedIndex, CTestRenderManagerFlushAccess::CurrentState());
      }
    }
    else if (action == 3)
    {
      const int index = retiringSlots[random() % retiringSlots.size()];
      ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteModelFrame(manager, *frames[index]));
      commitModel(index, CTestRenderManagerFlushAccess::FreeState());
    }
    else
    {
      const int index = logicalOwners[random() % logicalOwners.size()];
      ASSERT_TRUE(CTestRenderManagerFlushAccess::RetireModelFrame(manager, *frames[index]));
      commitModel(index, CTestRenderManagerFlushAccess::RetiringState());
    }

    compare();
  }
}


TEST(TestRenderManagerOwnershipValidation, ActiveSlotWithoutPresentationClosesContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 801);
  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);
  CTestRenderManagerFlushAccess::SetSlotPresentation(manager, 1, std::nullopt);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "active-without-frame"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 4);
}

TEST(TestRenderManagerOwnershipValidation, InactiveSlotWithPresentationClosesContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 802);
  CTestRenderManagerFlushAccess::SetSlotPresentation(manager, 1, frame);
  CTestRenderManagerFlushAccess::SetBackendHandle(manager, 1, frame.handle);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "inactive-with-frame"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 4);
}

TEST(TestRenderManagerOwnershipValidation, DuplicateCurrentOwnersCloseContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(1, 803);
  const auto second = CTestRenderManagerFlushAccess::MakeFrame(2, 804);
  CTestRenderManagerFlushAccess::SetCurrent(manager, first);
  CTestRenderManagerFlushAccess::SetSecondCurrent(manager, second);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "duplicate-current"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 5);
}

TEST(TestRenderManagerOwnershipValidation, DuplicatePastOwnersCloseContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(1, 805);
  const auto second = CTestRenderManagerFlushAccess::MakeFrame(2, 806);
  CTestRenderManagerFlushAccess::SetPast(manager, first);
  CTestRenderManagerFlushAccess::SetSecondPast(manager, second);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "duplicate-past"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 5);
}

TEST(TestRenderManagerOwnershipValidation, DuplicateQueueReferenceClosesContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 807);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  CTestRenderManagerFlushAccess::AddQueuedReference(manager, frame.handle);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "duplicate-queue-ref"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 4);
}

TEST(TestRenderManagerOwnershipValidation, QueuedSlotWithoutReferenceClosesContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 808);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  CTestRenderManagerFlushAccess::ClearQueuedReferences(manager);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "missing-queue-ref"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 4);
}

TEST(TestRenderManagerOwnershipValidation, CurrentRoleStateMismatchClosesContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 809);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  CTestRenderManagerFlushAccess::SetQueuedState(manager, 1);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "current-role-mismatch"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 4);
}


TEST(TestRenderManagerOwnershipValidation, RetiringWithoutReasonClosesContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 810);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);
  CTestRenderManagerFlushAccess::SetNoRetirementReason(manager, frame.handle.index);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "retiring-without-reason"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 4);
}

TEST(TestRenderManagerOwnershipValidation, NonRetiringWithReasonClosesContainment)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 811);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  CTestRenderManagerFlushAccess::SetSupersededRetirementReason(
      manager, frame.handle.index);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "non-retiring-with-reason"));
  ExpectOwnershipContainment(manager);
  CTestRenderManagerFlushAccess::ResetAfterOwnershipValidationTest(manager, 4);
}


TEST(TestRenderManagerRendererLifecycle, OffThreadMutationIsRejected)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::UsesRenderer(manager, &renderer));

  auto mutation = std::async(
      std::launch::async,
      [&manager]()
      {
        return CTestRenderManagerFlushAccess::TrySetRendererOffThread(
            manager, nullptr);
      });

  EXPECT_FALSE(mutation.get());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::UsesRenderer(manager, &renderer));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::UsesRenderer(manager, &renderer));
}

TEST(TestRenderManagerFlushTransaction, ExactRequestsCompleteIndependently)
{
  auto requestA = std::make_shared<RenderFlushTransaction>(
      101, RenderFlushRequest{RenderFlushReason::TIMELINE_INVALIDATION});
  auto requestB = std::make_shared<RenderFlushTransaction>(
      102, RenderFlushRequest{RenderFlushReason::RECONFIGURE});

  ASSERT_NE(requestA->RequestId(), requestB->RequestId());

  auto waiterA =
      std::async(std::launch::async, [requestA]() { return requestA->Wait(2s); });
  auto waiterB =
      std::async(std::launch::async, [requestB]() { return requestB->Wait(2s); });

  EXPECT_TRUE(requestB->Complete(true));
  EXPECT_EQ(waiterB.wait_for(250ms), std::future_status::ready);
  EXPECT_TRUE(waiterB.get());

  EXPECT_EQ(waiterA.wait_for(0ms), std::future_status::timeout);
  EXPECT_FALSE(requestA->IsComplete());
  EXPECT_TRUE(requestB->IsComplete());

  EXPECT_TRUE(requestA->Complete(true));
  EXPECT_EQ(waiterA.wait_for(250ms), std::future_status::ready);
  EXPECT_TRUE(waiterA.get());
}

TEST(TestRenderManagerFlushTransaction, CompletionCannotBeResetOrReused)
{
  auto requestA = std::make_shared<RenderFlushTransaction>(
      201, RenderFlushRequest{RenderFlushReason::RECONFIGURE});
  auto requestB = std::make_shared<RenderFlushTransaction>(
      202, RenderFlushRequest{RenderFlushReason::SHUTDOWN});

  EXPECT_TRUE(requestA->Complete(true));
  EXPECT_TRUE(requestA->Wait(0ms));

  EXPECT_FALSE(requestB->IsComplete());
  EXPECT_FALSE(requestB->Wait(0ms));

  EXPECT_FALSE(requestA->Complete(false));
  EXPECT_TRUE(requestA->Succeeded());
  EXPECT_FALSE(requestB->IsComplete());

  EXPECT_TRUE(requestB->Complete(true));
  EXPECT_TRUE(requestB->Wait(0ms));
}

TEST(TestRenderManagerFlushTransaction, RejectedExecutionPropagatesAsFailure)
{
  auto request = std::make_shared<RenderFlushTransaction>(203, RenderFlushRequest{});

  EXPECT_TRUE(request->Complete(false));
  EXPECT_TRUE(request->Wait(0ms));
  EXPECT_TRUE(request->IsComplete());
  EXPECT_FALSE(request->Succeeded());
}

TEST(TestRendererDRMPRIMEFlush, TypedRequestsNeverPreserveGenerationBoundImports)
{
  EXPECT_FALSE(DRMPRIME::AllowsFlushReuse({RenderFlushReason::TIMELINE_INVALIDATION}));
  EXPECT_FALSE(DRMPRIME::AllowsFlushReuse({RenderFlushReason::RECONFIGURE}));
  EXPECT_FALSE(DRMPRIME::AllowsFlushReuse({RenderFlushReason::SHUTDOWN}));
}

TEST(TestRendererDRMPRIMEFlush, DirectScanoutRemainsIncompleteUntilGenerationChanges)
{
  EXPECT_FALSE(DRMPRIME::DirectReleaseComplete({2, 41}, true));
  EXPECT_TRUE(DRMPRIME::DirectReleaseComplete({}, true));
  EXPECT_TRUE(DRMPRIME::DirectReleaseComplete({2, 42}, false));
}

TEST(TestRendererDRMPRIMEFlush, GLESRequiresExactFenceCompletion)
{
  EXPECT_TRUE(DRMPRIME::GLESReleaseComplete(0, 0, false, false));
  EXPECT_TRUE(DRMPRIME::GLESReleaseComplete(41, 0, false, false));
  EXPECT_FALSE(DRMPRIME::GLESReleaseComplete(41, 40, true, true));
  EXPECT_FALSE(DRMPRIME::GLESReleaseComplete(41, 41, false, false));
  EXPECT_FALSE(DRMPRIME::GLESReleaseComplete(41, 41, true, false));
  EXPECT_TRUE(DRMPRIME::GLESReleaseComplete(41, 41, true, true));
}

TEST(TestRenderManagerReconfigure, RetiresAllLogicalOwnersBeforeReplacement)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(1, 71);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(2, 72);
  const auto past = CTestRenderManagerFlushAccess::MakeFrame(3, 73);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetPast(manager, past);

  RendererFlushResult complete;
  complete.slots = {
      MakeFlushSlot(1, 71, false, false, false, RendererReleaseStatus::RELEASED),
      MakeFlushSlot(2, 72, false, false, false, RendererReleaseStatus::RELEASED),
      MakeFlushSlot(3, 73, false, false, false, RendererReleaseStatus::RELEASED)
  };

  EXPECT_TRUE(CTestRenderManagerFlushAccess::ReconcileForReplacement(manager, complete));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);

  ASSERT_EQ(renderer.retirementNotifications.size(), 3U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, queued.handle);
  EXPECT_EQ(renderer.retirementNotifications[1].handle, current.handle);
  EXPECT_EQ(renderer.retirementNotifications[2].handle, past.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerReconfigure,
     PendingRetirementNotificationCompletesThroughExactReplacementRelease)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 74, 0.0, FS_NONE,
      CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::BACKEND_RETAINED);

  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::SUBMISSION_REJECTED));

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::RetirementNotificationPending(
          manager, frame.handle));
  EXPECT_TRUE(renderer.retirementNotifications.empty());
  EXPECT_TRUE(renderer.releasedHandles.empty());

  // A truthful flush supplies no synthetic terminal-completion evidence.
  // Replacement must finish the existing exact retirement handshake while
  // this renderer lifetime is still alive.
  RendererFlushResult noCompletionEvidence;
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::ReconcileForReplacement(
          manager, noCompletionEvidence));

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);

  ASSERT_EQ(renderer.releasedHandles.size(), 1U);
  EXPECT_EQ(renderer.releasedHandles[0], frame.handle);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

class CSemanticGeometryTestRenderSystem final : public CRenderSystemBase
{
public:
  bool InitRenderSystem() override { return true; }
  bool DestroyRenderSystem() override { return true; }
  bool ResetRenderSystem(int, int) override { return true; }
  bool BeginRender() override { return true; }
  bool EndRender() override { return true; }
  void PresentRender(bool, bool) override {}
  bool ClearBuffers(KODI::UTILS::COLOR::Color) override { return true; }
  bool IsExtSupported(const char*) const override { return false; }
  void SetViewPort(const CRect&) override {}
  void GetViewPort(CRect&) override {}
  void SetScissors(const CRect&) override {}
  void ResetScissors() override {}
  void CaptureStateBlock() override {}
  void ApplyStateBlock() override {}
  void SetCameraPosition(const CPoint&, int, int, float) override {}
};

class SemanticGeometryFastPathTestContext final
{
public:
  CSemanticGeometryTestRenderSystem renderSystem;
  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration winSystemRegistration{&winSystem};
  CDVDClock clock;
  CTestSubmissionRenderer renderer{RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE};
  CRenderManager manager{clock, nullptr};
  VideoPicture picture;

  explicit SemanticGeometryFastPathTestContext(
      const std::string& stereoMode = "mono",
      unsigned int initialFlags = CONF_FLAGS_FULLSCREEN)
    : previousPixelRatio(CDisplaySettings::GetInstance().GetPixelRatio()),
      previousZoom(CDisplaySettings::GetInstance().GetZoomAmount()),
      previousVerticalShift(CDisplaySettings::GetInstance().GetVerticalShift()),
      previousNonlinear(CDisplaySettings::GetInstance().IsNonLinearStretched())
  {
    winSystem.renderSystem = &renderSystem;
    auto& graphics = winSystem.GetGfxContext();
    graphics.SetViewWindow(0.0F, 0.0F, 1920.0F, 1080.0F);
    picture.iWidth = 1920;
    picture.iHeight = 1080;
    picture.iDisplayWidth = 1920;
    picture.iDisplayHeight = 1080;
    picture.stereoMode = stereoMode;
    picture.identity = {4, 10, 2};
    renderer.SetRenderFlagsForTest(initialFlags);
    renderer.RefreshPresentationGeometry(picture, 0);
    CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, picture, 0, 4);
  }

  ~SemanticGeometryFastPathTestContext()
  {
    CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
    CDisplaySettings::GetInstance().SetPixelRatio(previousPixelRatio);
    CDisplaySettings::GetInstance().SetZoomAmount(previousZoom);
    CDisplaySettings::GetInstance().SetVerticalShift(previousVerticalShift);
    CDisplaySettings::GetInstance().SetNonLinearStretched(previousNonlinear);
  }

  bool Configure(const VideoPicture& next)
  {
    return manager.Configure(next, 24.0F, 0, 4);
  }

  std::optional<KODI::VIDEO::VideoSemanticGeometrySnapshot> Semantic() const
  {
    return CTestRenderManagerFlushAccess::SemanticGeometry(manager);
  }

  CRect SourceRect() const
  {
    CRect source;
    CRect destination;
    CRect view;
    renderer.GetVideoRect(source, destination, view);
    return source;
  }

private:
  const float previousPixelRatio;
  const float previousZoom;
  const float previousVerticalShift;
  const bool previousNonlinear;
};

TEST(TestRenderManagerConfigure, SemanticFastPathReusesSameResourceAndIdentity)
{
  SemanticGeometryFastPathTestContext context;
  const auto before = context.Semantic();
  ASSERT_TRUE(before);

  ASSERT_TRUE(context.Configure(context.picture));

  const auto after = context.Semantic();
  ASSERT_TRUE(after);
  EXPECT_EQ(after->identity, before->identity);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::UsesRenderer(context.manager, &context.renderer));
  EXPECT_EQ(context.renderer.configureCalls, 0);
  EXPECT_EQ(context.renderer.flushCalls, 0);
}

TEST(TestRenderManagerConfigure, SemanticFastPathRecomputesDisplayAspectWithoutResourceRebuild)
{
  SemanticGeometryFastPathTestContext context;
  const auto before = context.Semantic();
  ASSERT_TRUE(before);

  VideoPicture changedDisplay;
  changedDisplay.SetParams(context.picture);
  changedDisplay.identity = context.picture.identity;
  changedDisplay.iDisplayWidth = 1600;
  changedDisplay.iDisplayHeight = 1000;
  ASSERT_TRUE(context.Configure(changedDisplay));

  const auto after = context.Semantic();
  ASSERT_TRUE(after);
  EXPECT_NE(after->identity, before->identity);
  EXPECT_NE(after->destination, before->destination);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::UsesRenderer(context.manager, &context.renderer));
  EXPECT_EQ(context.renderer.configureCalls, 0);
  EXPECT_EQ(context.renderer.flushCalls, 0);
}

TEST(TestRenderManagerConfigure, SemanticFastPathChangesStereoModeAndPreservesCadence)
{
  SemanticGeometryFastPathTestContext context(
      "right_left", CONF_FLAGS_FULLSCREEN | GetFlagsStereoMode("right_left"));
  auto& graphics = context.winSystem.GetGfxContext();
  graphics.SetStereoView(RenderStereoView::LEFT);
  context.renderer.RefreshPresentationGeometry(context.picture, 0);
  const auto before = context.Semantic();
  ASSERT_TRUE(before);
  EXPECT_EQ(CONF_FLAGS_STEREO_CADENCE(context.renderer.RenderFlagsForTest()),
            CONF_FLAGS_STEREO_CADANCE_RIGHT_LEFT);
  EXPECT_EQ(context.SourceRect(), CRect(960, 0, 1920, 1080));
  const unsigned int unrelatedFlags =
      context.renderer.RenderFlagsForTest() &
      ~(CONF_FLAGS_STEREO_MODE_MASK(~0u) | CONF_FLAGS_STEREO_CADENCE(~0u));

  VideoPicture changedMode;
  changedMode.SetParams(context.picture);
  changedMode.identity = context.picture.identity;
  changedMode.stereoMode = "top_bottom";
  ASSERT_TRUE(context.Configure(changedMode));

  const auto after = context.Semantic();
  ASSERT_TRUE(after);
  EXPECT_NE(after->identity, before->identity);
  EXPECT_EQ(CONF_FLAGS_STEREO_MODE_MASK(context.renderer.RenderFlagsForTest()),
            CONF_FLAGS_STEREO_MODE_TAB);
  EXPECT_EQ(CONF_FLAGS_STEREO_CADENCE(context.renderer.RenderFlagsForTest()),
            CONF_FLAGS_STEREO_CADANCE_RIGHT_LEFT);
  EXPECT_NE(context.SourceRect(), CRect(960, 0, 1920, 1080));
  EXPECT_EQ(context.SourceRect(), CRect(0, 540, 1920, 1080));
  EXPECT_EQ(context.renderer.RenderFlagsForTest() &
                ~(CONF_FLAGS_STEREO_MODE_MASK(~0u) | CONF_FLAGS_STEREO_CADENCE(~0u)),
            unrelatedFlags);
  EXPECT_EQ(context.renderer.configureCalls, 0);
  EXPECT_EQ(context.renderer.flushCalls, 0);
}

TEST(TestRenderManagerConfigure, SemanticFastPathFrameSequenceChangeRetainsIdentity)
{
  SemanticGeometryFastPathTestContext context;
  const auto before = context.Semantic();
  ASSERT_TRUE(before);

  VideoPicture nextFrame;
  nextFrame.SetParams(context.picture);
  nextFrame.identity = context.picture.identity;
  ++nextFrame.identity.sequence;
  ASSERT_TRUE(context.Configure(nextFrame));

  const auto after = context.Semantic();
  ASSERT_TRUE(after);
  EXPECT_EQ(after->identity, before->identity);
  EXPECT_EQ(after->source, before->source);
  EXPECT_EQ(context.renderer.configureCalls, 0);
  EXPECT_EQ(context.renderer.flushCalls, 0);
}

TEST(TestRenderManagerConfigure, MetadataOnlyDifferenceUsesExistingRenderer)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  VideoPicture configured;
  configured.iWidth = 1920;
  configured.iHeight = 1080;
  configured.sourceColorState = CTestRenderManagerFlushAccess::SourceState();
  configured.color_transfer = AVCOL_TRC_BT709;
  VideoPicture metadataOnly;
  metadataOnly.SetParams(configured);
  metadataOnly.color_transfer = AVCOL_TRC_SMPTE2084;
  metadataOnly.color_primaries = AVCOL_PRI_BT2020;
  metadataOnly.hdrType = StreamHdrType::HDR_TYPE_HDR10;
  metadataOnly.hasDisplayMetadata = true;
  metadataOnly.hasLightMetadata = true;
  metadataOnly.lightMetadata.MaxCLL = 1000;
  metadataOnly.sourceColorState.classification = KODI::VIDEO::VideoSourceClassification::HDR10;

  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, configured, 0, 4);
  EXPECT_TRUE(manager.Configure(metadataOnly, 0.0F, 0, 4));
  EXPECT_EQ(renderer.configChangedCalls, 1);
  EXPECT_EQ(renderer.configureCalls, 0);
  EXPECT_EQ(renderer.flushCalls, 0);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerConfigure, PublishesConfiguredRendererMethodWithExecutionLifetime)
{
  // Scoped: a process-thread mark left on the global messenger leaks into later tests.
  CScopedProcessThreadMessenger processThreadMessenger;
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);

  VideoPicture picture;
  CTestRenderManagerFlushAccess::PrepareRenderThreadConfigurationForTest(
      manager, picture, 24.0F, 0, 3);

  CScopedReplacementRendererFactory factory;
  g_configuredRendererMethod = RENDER_METHOD_STANDALONE_LIBPLACEBO;

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RunRenderThreadConfigure(manager));
  ASSERT_NE(g_replacementCandidate, nullptr);

  const auto executionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  ASSERT_NE(executionGeneration, 0U);

  auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 42);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  const auto info = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(info.IsCurrent());
  ASSERT_EQ(info.rendererCapabilities.rendererExecutionGeneration, executionGeneration);
  ASSERT_TRUE(info.rendererCapabilities.activeRenderMethod.has_value());
  EXPECT_EQ(*info.rendererCapabilities.activeRenderMethod,
            RENDER_METHOD_STANDALONE_LIBPLACEBO);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
  delete g_replacementCandidate;
}

TEST(TestRenderManagerConfigure,
     ReplacementRendererInheritsUnchangedCanonicalSourceLifetimeBeforePublication)
{
  // Scoped: a process-thread mark left on the global messenger leaks into later tests.
  CScopedProcessThreadMessenger processThreadMessenger;
  CDVDClock clock;
  clock.SetTimelineGeneration(3);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);

  VideoPicture picture;
  picture.iWidth = 1920;
  picture.iHeight = 1080;
  CTestRenderManagerFlushAccess::PrepareRenderThreadConfigurationForTest(
      manager, picture, 24.0F, 0, 3);
  manager.UpdateSourceLifetimeEpoch(3, "TEST_INITIAL");
  const uint64_t lifetimeGeneration =
      CTestRenderManagerFlushAccess::SourceLifetimeAuthorityGeneration(manager);
  ASSERT_NE(lifetimeGeneration, 0U);

  CScopedReplacementRendererFactory factory;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RunRenderThreadConfigure(manager));
  auto* const rendererA = g_replacementCandidate;
  ASSERT_NE(rendererA, nullptr);
  ASSERT_EQ(g_replacementFactoryCalls, 1U);
  ASSERT_EQ(rendererA->sourceLifetimeAuthorities.size(), 1U);
  EXPECT_EQ(rendererA->sourceLifetimeAuthorities.front(),
            (VideoSourceLifetimeIdentity{3, 3}));

  // Force a renderer replacement without changing the canonical epoch or
  // timeline. The caller waits for the render-thread configure transaction,
  // which this test drives explicitly, just as the real render loop does.
  auto callerConfigure = std::async(std::launch::async,
                                    [&manager, &picture]()
                                    { return manager.Configure(picture, 24.0F, 1, 3); });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (!CTestRenderManagerFlushAccess::RenderThreadConfigurePending(manager) &&
         callerConfigure.wait_for(0ms) != std::future_status::ready &&
         std::chrono::steady_clock::now() < deadline)
  {
    std::this_thread::yield();
  }
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RenderThreadConfigurePending(manager));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RunRenderThreadConfigure(manager));
  ASSERT_TRUE(callerConfigure.get());

  auto* const rendererB = g_replacementCandidate;
  ASSERT_NE(rendererB, nullptr);
  EXPECT_EQ(g_replacementFactoryCalls, 2U);
  ASSERT_EQ(rendererB->sourceLifetimeAuthorities.size(), 1U);
  EXPECT_EQ(rendererB->sourceLifetimeAuthorities.front(),
            (VideoSourceLifetimeIdentity{3, 3}));
  EXPECT_EQ(CTestRenderManagerFlushAccess::SourceLifetimeAuthorityGeneration(manager),
            lifetimeGeneration);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
  delete rendererB;
}

TEST(TestRenderManagerConfigure, FastPathObservesLifecycleUnderPresentationLock)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);

  VideoPicture configured;
  configured.iWidth = 1920;
  configured.iHeight = 1080;
  configured.sourceColorState = CTestRenderManagerFlushAccess::SourceState();

  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, configured, 0, 4);

  std::promise<void> configureStarted;
  auto presentationLock = CTestRenderManagerFlushAccess::LockPresentation(manager);
  auto configure = std::async(std::launch::async,
                              [&]()
                              {
                                configureStarted.set_value();
                                return manager.Configure(configured, 0.0F, 0, 4);
                              });

  configureStarted.get_future().wait();
  EXPECT_EQ(configure.wait_for(0ms), std::future_status::timeout);

  CTestRenderManagerFlushAccess::SetPresentationLifecycleLocked(
      manager, KODI::VIDEO::PresentationLifecycleState::SHUTDOWN, false);
  presentationLock.unlock();

  EXPECT_FALSE(configure.get());
  EXPECT_EQ(renderer.configChangedCalls, 0);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerConfigure, ConcurrentLifecycleAndGUIUpdatesRejectAfterClosure)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);

  VideoPicture configured;
  configured.iWidth = 1920;
  configured.iHeight = 1080;
  configured.sourceColorState = CTestRenderManagerFlushAccess::SourceState();

  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, configured, 0, 4);

  constexpr int ITERATIONS = 2000;
  std::atomic_bool start{false};
  std::atomic_bool closurePublished{false};
  std::atomic_int acceptedAfterClosure{0};

  auto configureLoop = std::async(std::launch::async,
                                  [&]()
                                  {
                                    while (!start.load(std::memory_order_acquire))
                                      std::this_thread::yield();

                                    for (int iteration = 0; iteration < ITERATIONS; ++iteration)
                                    {
                                      const bool configuredResult =
                                          manager.Configure(configured, 0.0F, 0, 4);
                                      if (closurePublished.load(std::memory_order_acquire) &&
                                          configuredResult)
                                      {
                                        ++acceptedAfterClosure;
                                      }
                                    }
                                  });

  auto lifecycleLoop = std::async(std::launch::async,
                                  [&]()
                                  {
                                    while (!start.load(std::memory_order_acquire))
                                      std::this_thread::yield();

                                    for (int iteration = 0; iteration < ITERATIONS; ++iteration)
                                    {
                                      {
                                        auto lock =
                                            CTestRenderManagerFlushAccess::LockPresentation(manager);
                                        CTestRenderManagerFlushAccess::
                                            SetPresentationLifecycleLocked(
                                                manager,
                                                KODI::VIDEO::PresentationLifecycleState::
                                                    RECONFIGURING,
                                                false);
                                      }
                                      {
                                        auto lock =
                                            CTestRenderManagerFlushAccess::LockPresentation(manager);
                                        CTestRenderManagerFlushAccess::
                                            SetPresentationLifecycleLocked(
                                                manager,
                                                KODI::VIDEO::PresentationLifecycleState::RUNNING,
                                                true);
                                      }
                                    }

                                    auto lock =
                                        CTestRenderManagerFlushAccess::LockPresentation(manager);
                                    CTestRenderManagerFlushAccess::SetPresentationLifecycleLocked(
                                        manager,
                                        KODI::VIDEO::PresentationLifecycleState::SHUTDOWN, false);
                                    closurePublished.store(true, std::memory_order_release);
                                  });

  auto guiLoop = std::async(std::launch::async,
                            [&]()
                            {
                              while (!start.load(std::memory_order_acquire))
                                std::this_thread::yield();

                              for (int iteration = 0; iteration < ITERATIONS; ++iteration)
                              {
                                auto lock =
                                    CTestRenderManagerFlushAccess::LockPresentation(manager);
                                CTestRenderManagerFlushAccess::SetRenderGUILocked(
                                    manager, (iteration % 2) == 0);
                              }
                            });

  start.store(true, std::memory_order_release);

  lifecycleLoop.get();
  guiLoop.get();
  configureLoop.get();

  EXPECT_EQ(acceptedAfterClosure.load(), 0);
  EXPECT_EQ(CTestRenderManagerFlushAccess::Lifecycle(manager),
            KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
  EXPECT_FALSE(manager.Configure(configured, 0.0F, 0, 4));

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerReconfigure, NeverRequestsBufferReuse)
{
  EXPECT_FALSE(RenderFlushRequest{RenderFlushReason::RECONFIGURE}.AllowsBufferReuse());
}

TEST(TestRenderManagerReconfigure, IncompletePhysicalReleaseBlocksReplacement)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 81);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  RendererFlushResult incomplete;
  incomplete.slots.push_back(MakeFlushSlot(1, 81, false, false, false, RendererReleaseStatus::PENDING));

  EXPECT_FALSE(CTestRenderManagerFlushAccess::ReconcileForReplacement(manager, incomplete));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
}

TEST(TestRenderManagerReconfigure, StaleCompletionCannotFreeNewerLifetime)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 91);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  RendererFlushResult stale;
  stale.slots.push_back(MakeFlushSlot(1, 90, false, false, false, RendererReleaseStatus::RELEASED));

  EXPECT_FALSE(CTestRenderManagerFlushAccess::ReconcileForReplacement(manager, stale));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
}

TEST(TestRenderManagerReconfigure, FailedReplacementLeavesExplicitUnconfiguredState)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);

  CTestRenderManagerFlushAccess::SetConfigurationResult(manager, false);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsUnconfigured(manager));
  EXPECT_FALSE(manager.IsConfigured());
}

TEST(TestRenderManagerShutdownAdmission, ClosureRejectsReservationWithoutAllocatingGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const uint64_t nextGeneration = CTestRenderManagerFlushAccess::NextGeneration(manager);

  manager.ClosePresentationAdmission();

  EXPECT_FALSE(manager.ReservePresentation({1, 1, 1}).has_value());
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager), nextGeneration);
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
}

TEST(TestRenderManagerShutdownAdmission, LateReservedPictureIsCancelledWithoutSubmission)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  VideoPicture picture{};
  picture.identity = {1, 7, 1};
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));

  manager.ClosePresentationAdmission();
  volatile std::atomic_bool stop{false};
  EXPECT_FALSE(manager
                   .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                    CRenderManager::PresentationRequestType::NORMAL, *reservation)
                   .Accepted());

  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
}

TEST(TestRenderManagerReservation, SuccessfulReservationExcludesSlotFromOtherProducer)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const VideoPictureIdentity firstIdentity{1, 1, 1};
  const VideoPictureIdentity secondIdentity{1, 2, 1};
  const auto first = manager.ReservePresentation(firstIdentity);
  const auto second = manager.ReservePresentation(secondIdentity);

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_NE(first->handle, second->handle);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *first));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *second));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelReservation(manager, *first));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelReservation(manager, *second));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerReservation, ExhaustedPoolCannotIssueObservationOnlyReservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto first = manager.ReservePresentation({1, 1, 1});
  const auto second = manager.ReservePresentation({1, 2, 1});
  const auto exhausted = manager.ReservePresentation({1, 3, 1});

  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_FALSE(exhausted.has_value());

  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelReservation(manager, *first));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelReservation(manager, *second));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerSubmission, RejectionReturnsReservedSlotToFree)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 7);
  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::CancelSubmission(manager, frame));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerSubmission, CancellationSourceMismatchPreservesBackendIdentity)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 17);
  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);
  CTestRenderManagerFlushAccess::SetQueuedState(manager, frame.handle.index);

  const bool wasQueued =
      CTestRenderManagerFlushAccess::SlotIsQueued(manager, frame.handle.index);
  const auto presentationHandleBefore =
      CTestRenderManagerFlushAccess::SlotPresentationHandle(manager, frame.handle.index);
  const auto backendBefore =
      CTestRenderManagerFlushAccess::BackendHandle(manager, frame.handle.index);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::CancelSubmission(manager, frame));
  EXPECT_EQ(CTestRenderManagerFlushAccess::SlotIsQueued(manager, frame.handle.index), wasQueued);
  EXPECT_EQ(CTestRenderManagerFlushAccess::SlotPresentationHandle(manager, frame.handle.index),
            presentationHandleBefore);
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, frame.handle.index),
            backendBefore);
}

TEST(TestRenderManagerSubmission, CancellationStaleGenerationPreservesBackendIdentity)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto incoming = CTestRenderManagerFlushAccess::MakeFrame(1, 27);
  const auto authoritative = CTestRenderManagerFlushAccess::MakeFrame(1, 28);
  CTestRenderManagerFlushAccess::SetSubmitting(manager, incoming);
  CTestRenderManagerFlushAccess::SetSlotPresentation(
      manager, incoming.handle.index, authoritative);

  const auto presentationHandleBefore =
      CTestRenderManagerFlushAccess::SlotPresentationHandle(manager, incoming.handle.index);
  const auto backendBefore =
      CTestRenderManagerFlushAccess::BackendHandle(manager, incoming.handle.index);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::CancelSubmission(manager, incoming));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::SlotPresentationHandle(manager, incoming.handle.index),
      presentationHandleBefore);
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, incoming.handle.index),
            backendBefore);
}

TEST(TestRenderManagerSubmission, CancellationBackendMismatchPreservesBothRecords)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 37);
  const RenderFrameHandle backend{frame.handle.index, 38};
  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);
  CTestRenderManagerFlushAccess::SetBackendHandle(manager, frame.handle.index, backend);

  const auto presentationHandleBefore =
      CTestRenderManagerFlushAccess::SlotPresentationHandle(manager, frame.handle.index);
  const auto backendBefore =
      CTestRenderManagerFlushAccess::BackendHandle(manager, frame.handle.index);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::CancelSubmission(manager, frame));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::SlotPresentationHandle(manager, frame.handle.index),
      presentationHandleBefore);
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, frame.handle.index),
            backendBefore);
}

TEST(TestRenderManagerSubmission, CancellationAllowsAbsentBackendIdentity)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 47);
  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);
  CTestRenderManagerFlushAccess::SetBackendHandle(manager, frame.handle.index, {});

  EXPECT_TRUE(CTestRenderManagerFlushAccess::CancelSubmission(manager, frame));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
}

TEST(TestRenderManagerColorState, SuccessfulSubmissionBindsExactOwnedSourceState)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  // Keep the renderer alive through CRenderManager teardown even if an ASSERT below returns
  // before the explicit SetRenderer(manager, nullptr) cleanup at the end of the test.
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, true);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.sourceTemporalState =
      KODI::VIDEO::MakeVideoSourceTemporalState(30000, 1001, false, false, 0);
  picture.pts = 0.0;
  picture.identity = {1, 7, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  picture.sourceColorState.dynamicMetadata.hdr10Plus = {
      KODI::VIDEO::DynamicMetadataStatus::MALFORMED,
      KODI::VIDEO::DynamicMetadataRole::SECONDARY_DIAGNOSTIC,
      true,
      {1, 2, 3, 4}};
  ASSERT_TRUE(picture.sourceColorState.IsStructurallyValid());
  const auto expected = picture.sourceColorState;
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  const auto placeholder = CTestRenderManagerFlushAccess::Submitting(manager, reservation->handle);
  ASSERT_TRUE(placeholder.has_value());
  EXPECT_EQ(placeholder->colorPolicy.rendererGeneration, 0U);

  volatile std::atomic_bool stop{false};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  policy.processing.toneMap = KODI::VIDEO::ToneMapMode::HDR_TO_SDR;
  policy.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::EXPLICIT_TONE_MAP;
  policy.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::HABLE;
  policy.processing.colorMap.toneMapParameter = 1.0;
  policy.processing.toneMap = KODI::VIDEO::ToneMapMode::HDR_TO_SDR;
  policy.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::EXPLICIT_TONE_MAP;
  policy.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::HABLE;
  policy.processing.colorMap.toneMapParameter = 1.0;
  policy.processing.fallback = {KODI::VIDEO::VideoColorFallbackMode::LEGACY_DIRECT,
                                KODI::VIDEO::VideoColorFallbackTrigger::RENDER_FAILURE};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  const auto outcome = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_RENDER_BOB,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
  ASSERT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::ACCEPTED);

  const auto queued = CTestRenderManagerFlushAccess::Queued(manager, reservation->handle);
  ASSERT_TRUE(queued.has_value());
  EXPECT_EQ(queued->identity.sequence, picture.identity.sequence);
  EXPECT_EQ(queued->handle, reservation->handle);
  EXPECT_TRUE(KODI::VIDEO::HasSameSemanticSourceState(queued->sourceColorState, expected));
  EXPECT_EQ(queued->sourceColorState.dynamicMetadata.hdr10Plus.payload,
            (std::vector<uint8_t>{1, 2, 3, 4}));
  EXPECT_EQ(queued->colorPolicy.rendererGeneration, policy.rendererGeneration);
  EXPECT_EQ(queued->colorPolicy.displayGeneration, policy.displayGeneration);
  EXPECT_EQ(queued->colorPolicy.settingsGeneration, policy.settingsGeneration);
  ASSERT_TRUE(renderer.submittedColorRequest.has_value());
  EXPECT_EQ(renderer.submittedColorRequest->identity.sequence, picture.identity.sequence);
  EXPECT_EQ(renderer.submittedColorRequest->handle, reservation->handle);
  EXPECT_EQ(renderer.submittedColorRequest->rendererGeneration, policy.rendererGeneration);
  EXPECT_EQ(renderer.submittedColorRequest->processing.colorMap.toneMapMethod,
            KODI::VIDEO::VideoToneMapMethod::HABLE);
  EXPECT_DOUBLE_EQ(renderer.submittedColorRequest->processing.colorMap.toneMapParameter, 1.0);
  EXPECT_EQ(renderer.submittedColorRequest->processing.fallback.mode,
            KODI::VIDEO::VideoColorFallbackMode::LEGACY_DIRECT);
  EXPECT_EQ(renderer.submittedColorRequest->visibleCrop.left, 0U);
  EXPECT_EQ(renderer.submittedColorRequest->source.dynamicMetadata.hdr10Plus.payload,
            (std::vector<uint8_t>{1, 2, 3, 4}));
  EXPECT_TRUE(renderer.submittedColorRequest->IsGenerationQualified());
  EXPECT_EQ(renderer.submittedColorRequest->fieldRequirement.sourceScan.fieldOrder,
            KODI::VIDEO::VideoSourceFieldOrder::TOP_FIRST);
  EXPECT_EQ(renderer.submittedColorRequest->fieldRequirement.executionScan.scan,
            KODI::VIDEO::VideoSourceScanType::INTERLACED);
  EXPECT_EQ(renderer.submittedColorRequest->fieldRequirement.sourceTemporal.frameRepeatPict,
            0);
  EXPECT_EQ(renderer.submittedColorRequest->fieldRequirement.deinterlace,
            KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB);
  EXPECT_EQ(renderer.submittedColorRequest->fieldRequirement.outputCadence,
            KODI::VIDEO::VideoFieldOutputCadence::FIELD_RATE);
  ASSERT_TRUE(renderer.submittedColorRequest->fieldRequirement.HasCompleteRequiredFieldFacts());
  ASSERT_TRUE(renderer.submittedColorRequest->fieldRequirement.fieldSequence);
  ASSERT_TRUE(renderer.submittedColorRequest->fieldRequirement.fieldTimestamps);
  EXPECT_EQ(renderer.submittedColorRequest->fieldRequirement.fieldSequence->fields[0].ordinal, 0);
  EXPECT_EQ(renderer.submittedColorRequest->fieldRequirement.fieldSequence->fields[1].ordinal, 1);
  EXPECT_EQ(renderer.submittedColorRequest->fieldRequirement.fieldTimestamps->fields[1].ticks,
            50'050);

  VideoPicture repeatedPicture;
  repeatedPicture.sourceScanState = picture.sourceScanState;
  repeatedPicture.executionScanState = picture.executionScanState;
  repeatedPicture.identity = {1, 8, 1};
  repeatedPicture.sourceColorState = picture.sourceColorState;
  repeatedPicture.pts = 0.0;
  repeatedPicture.sourceTemporalState =
      KODI::VIDEO::MakeVideoSourceTemporalState(30000, 1001, false, false, 1);
  const auto repeatedReservation = manager.ReservePresentation(repeatedPicture.identity);
  ASSERT_TRUE(repeatedReservation);
  const int submissionsBeforeRejectedBob = renderer.submissionCalls;
  const auto repeatedOutcome = manager.AddVideoPicture(
      repeatedPicture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_RENDER_BOB,
      CRenderManager::PresentationRequestType::NORMAL, *repeatedReservation, policy);
  EXPECT_EQ(repeatedOutcome.result,
            CRenderManager::PictureSubmissionResult::FIELD_EXECUTION_UNQUALIFIED);
  EXPECT_EQ(renderer.submissionCalls, submissionsBeforeRejectedBob)
      << "incomplete field timing must be rejected before backend ownership is acquired";
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, repeatedReservation->handle.index));
  EXPECT_EQ(renderer.configureCalls, 0);
  EXPECT_EQ(renderer.flushCalls, 0);

  picture.sourceColorState.Reset();
  EXPECT_TRUE(KODI::VIDEO::HasSameSemanticSourceState(queued->sourceColorState, expected));
  EXPECT_EQ(renderer.submittedColorRequest->source.dynamicMetadata.hdr10Plus.payload,
            (std::vector<uint8_t>{1, 2, 3, 4}));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport, DirectHdr10UsesOrdinarySubmissionRegardlessOfReason)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 401, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  EXPECT_TRUE(manager
                  .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL, *reservation,
                                   policy)
                  .Accepted());
  EXPECT_EQ(renderer.submissionCalls, 1);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  EXPECT_FALSE(renderer.submittedColorRequest.has_value());
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport, UnknownProgressiveSourceUsesOrdinaryFallbackSubmission)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.colorCapabilities.sourceImport =
      KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 405, 1};
  picture.sourceColorState.classification =
      KODI::VIDEO::VideoSourceClassification::UNKNOWN;
  auto& layout = picture.sourceColorState.layout;
  layout.kind = KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES;
  layout.decodedWidth = layout.visibleWidth = layout.codedWidth = 3840;
  layout.decodedHeight = layout.visibleHeight = layout.codedHeight = 2160;
  layout.pixelFormat = AV_PIX_FMT_P010LE;
  layout.planeCount = 2;
  layout.sampleDepth = 10;
  layout.storageDepth = 16;
  layout.packing = {10, 16, 6, KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED};
  ASSERT_TRUE(picture.sourceColorState.IsStructurallyValid());

  const auto policy = manager.ResolveColorPolicy(picture);
  ASSERT_EQ(policy.execution, KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK);
  ASSERT_EQ(policy.safeFallbackExecution,
            KODI::VIDEO::SafeFallbackExecution::DIRECT_PRESENTATION);
  ASSERT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(picture.sourceColorState, policy),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT);

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  volatile std::atomic_bool stop{false};
  EXPECT_TRUE(manager
                  .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::RECOVERY, *reservation,
                                   policy)
                  .Accepted());
  EXPECT_EQ(renderer.submissionCalls, 1);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  EXPECT_FALSE(renderer.submittedColorRequest.has_value());
  ASSERT_TRUE(renderer.submittedColorOutput.has_value());
  EXPECT_EQ(renderer.submittedColorOutput->encoding,
            KODI::VIDEO::OutputEncoding::SDR_BT709);
  EXPECT_EQ(renderer.submittedColorOutput->outputSignal.decision,
            KODI::VIDEO::OutputStaticMetadataDecision::OMIT);
  EXPECT_EQ(renderer.submittedColorOutput->outputSignal.equivalence,
            KODI::VIDEO::OutputMetadataEquivalence::NOT_PROVEN);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport, QualifiedDispositionUsesQualifiedSubmissionDespiteReason)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 402, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  policy.reason = KODI::VIDEO::PolicyReason::UNKNOWN_SOURCE;
  policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  policy.processing.toneMap = KODI::VIDEO::ToneMapMode::HDR_TO_SDR;
  policy.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::EXPLICIT_TONE_MAP;
  policy.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::HABLE;
  policy.processing.colorMap.toneMapParameter = 1.0;
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  EXPECT_TRUE(manager
                  .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL, *reservation,
                                   policy)
                  .Accepted());
  EXPECT_EQ(renderer.submissionCalls, 1);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 1);
  ASSERT_TRUE(renderer.submittedColorRequest.has_value());
  ASSERT_TRUE(renderer.submittedColorOutput.has_value());
  EXPECT_EQ(renderer.submittedColorOutput->outputSignal.decision,
            KODI::VIDEO::OutputStaticMetadataDecision::OMIT);
  EXPECT_EQ(renderer.submittedColorRequest->execution,
            KODI::VIDEO::ColorExecutionDisposition::QUALIFIED);
  EXPECT_EQ(renderer.submittedColorRequest->rendererExecutionGeneration,
            renderer.ExecutionGeneration());
  EXPECT_NE(renderer.submittedColorRequest->rendererExecutionGeneration, 0U);

  ++picture.identity.sequence;
  policy.disposition = KODI::VIDEO::PolicyDisposition::SAFE_FALLBACK;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK;
  policy.safeFallbackExecution =
      KODI::VIDEO::SafeFallbackExecution::QUALIFIED_PROCESSING;
  const auto fallbackReservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(fallbackReservation.has_value());
  EXPECT_TRUE(manager
                  .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL,
                                   *fallbackReservation, policy)
                  .Accepted());
  EXPECT_EQ(renderer.submissionCalls, 2);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 2);
  ASSERT_TRUE(renderer.submittedColorRequest.has_value());
  EXPECT_EQ(renderer.submittedColorRequest->execution,
            KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK);
  EXPECT_EQ(renderer.submittedColorRequest->safeFallbackExecution,
            KODI::VIDEO::SafeFallbackExecution::QUALIFIED_PROCESSING);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerRendererExecutionLifetime,
     TestInjectionBindsEachReplacementBeforeQualifiedSubmission)
{
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestSubmissionRenderer first(RendererSubmissionStatus::ACCEPTED,
                                RendererSubmissionCapacity::AVAILABLE);
  CTestSubmissionRenderer successor(RendererSubmissionStatus::ACCEPTED,
                                    RendererSubmissionCapacity::AVAILABLE);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &first));
  const uint64_t firstGeneration = first.ExecutionGeneration();
  EXPECT_EQ(firstGeneration,
            CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager));
  EXPECT_NE(firstGeneration, 0U);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &successor));
  EXPECT_GT(successor.ExecutionGeneration(), firstGeneration);
  EXPECT_EQ(first.ExecutionGeneration(), firstGeneration);
  EXPECT_EQ(successor.ExecutionGeneration(),
            CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerRendererExecutionLifetime,
     CapabilityPublicationDoesNotFabricateANewExecutionLifetime)
{
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const uint64_t executionGeneration = renderer.ExecutionGeneration();
  ASSERT_NE(executionGeneration, 0U);

  const auto initial =
      CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, {});
  auto changed = initial.snapshots;
  changed.renderer.sourceImport = KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  const auto publication =
      CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, changed);

  EXPECT_GT(publication.snapshots.renderer.generation, initial.snapshots.renderer.generation);
  EXPECT_EQ(renderer.ExecutionGeneration(), executionGeneration);
  EXPECT_EQ(CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager),
            executionGeneration);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerColorTransport, QualifiedAdmissionRejectsBeforeLegacyOrBackendSubmission)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.qualifiedExecutionExact = false;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 406, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                       AVCOL_SPC_BT2020_NCL,
                                       KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  policy.processing.toneMap = KODI::VIDEO::ToneMapMode::HDR_TO_SDR;
  policy.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::EXPLICIT_TONE_MAP;
  policy.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::HABLE;
  policy.processing.colorMap.toneMapParameter = 1.0;
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation);
  volatile std::atomic_bool stop{false};
  const auto outcome = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::QUALIFIED_EXECUTION_REJECTED);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  EXPECT_EQ(renderer.submissionCalls, 0);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport, GraphOperationBusyAdmissionRetainsPictureBeforeTicket)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.forcedAdmissionRejection =
      KODI::VIDEO::RendererQualifiedExecutionRejection::GRAPH_OPERATION_BUSY;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  VideoPicture picture;
  picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
  picture.identity = {1, 407, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                       AVCOL_SPC_BT2020_NCL,
                                       KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  policy.processing.toneMap = KODI::VIDEO::ToneMapMode::HDR_TO_SDR;
  policy.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::EXPLICIT_TONE_MAP;
  policy.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::HABLE;
  policy.processing.colorMap.toneMapParameter = 1.0;
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation);
  const auto nextTicketBefore =
      CTestRenderManagerFlushAccess::NextVideoWorkTicketIdentity(manager);
  const auto sourceAuthorityUpdatesBefore = renderer.sourceLifetimeAuthorities.size();
  volatile std::atomic_bool stop{false};
  const auto outcome = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);

  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::GRAPH_OPERATION_BUSY);
  EXPECT_FALSE(outcome.Accepted());
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextVideoWorkTicketIdentity(manager),
            nextTicketBefore);
  EXPECT_EQ(renderer.sourceLifetimeAuthorities.size(), sourceAuthorityUpdatesBefore);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  EXPECT_EQ(renderer.submissionCalls, 0);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport, GraphOperationBusySubmissionRollsBackExactTicket)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::OPERATION_BUSY,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const PresentationTargetOutputProjection projection{
      OutputSurfaceEncoding::SDR, OutputColorPrimaries::BT709, OutputColorTransfer::SDR,
      OutputColorRange::FULL, OutputEncoding::SDR_BT709};
  const auto target = BuildPresentationTargetIdentity(
      KODI::WINDOWING::PresentationSurfaceIdentity{1},
      KODI::WINDOWING::PresentationDrawableGeneration{1}, projection,
      {PresentationTargetComponentModel::RGB, PresentationTargetPrecisionRequirement::UNKNOWN,
       PresentationTargetAlphaRequirement::UNKNOWN});
  ASSERT_TRUE(target);
  RendererOutputExecutionBinding binding;
  binding.owner = {1};
  binding.runtimeGeneration = 1;
  binding.outputPolicy = {1, 1};
  binding.outputEnvironment = {1, 1};
  binding.executionContextGeneration = 1;
  binding.presentationGeneration = {1};
  binding.presentationIdentity = *target;
  ASSERT_TRUE(binding.IsValid());
  renderer.forcedOutputBinding = binding;

  VideoPicture picture;
  picture.sourceScanState = MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState = MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
  picture.identity = {1, 408, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084,
                                       AVCOL_SPC_BT2020_NCL, VideoColorRange::LIMITED,
                                       AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = PolicyDisposition::SUPPORTED;
  policy.execution = ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = ProcessingPath::COLOR_PROCESSOR;
  policy.processing.toneMap = ToneMapMode::HDR_TO_SDR;
  policy.processing.colorMap.mode = VideoColorMapMode::EXPLICIT_TONE_MAP;
  policy.processing.colorMap.toneMapMethod = VideoToneMapMethod::HABLE;
  policy.processing.colorMap.toneMapParameter = 1.0;
  policy.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = VideoOutputMode::SDR;

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation);
  std::optional<CTestRenderManagerFlushAccess::SubmissionSnapshot> submittedFrame;
  renderer.submissionObserver = [&](const RenderFrameHandle& handle) {
    submittedFrame =
        CTestRenderManagerFlushAccess::SubmittingPresentation(manager, handle);
  };
  const auto nextTicketBefore =
      CTestRenderManagerFlushAccess::NextVideoWorkTicketIdentity(manager);
  volatile std::atomic_bool stop{false};
  const auto outcome = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);

  ASSERT_TRUE(submittedFrame);
  ASSERT_TRUE(submittedFrame->workTicket);
  EXPECT_EQ(submittedFrame->identity, picture.identity);
  EXPECT_EQ(submittedFrame->handle, reservation->handle);
  EXPECT_EQ(submittedFrame->workTicket->source, picture.identity);
  EXPECT_EQ(submittedFrame->workTicket->handle, reservation->handle);
  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::GRAPH_OPERATION_BUSY);
  EXPECT_FALSE(outcome.Accepted());
  EXPECT_EQ(renderer.submissionCalls, 1);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 1);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextVideoWorkTicketIdentity(manager),
            nextTicketBefore + 1);
  EXPECT_EQ(manager.GetVideoPresentationWorkTicketState(*submittedFrame->workTicket),
            VideoPresentationWorkTicketState::TERMINAL);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  EXPECT_TRUE(renderer.releasedHandles.empty());
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport, QualifiedSignalRejectionStopsBeforeBackendSubmission)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.colorOutputStatus = KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 403, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  policy.processing.toneMap = KODI::VIDEO::ToneMapMode::HDR_TO_SDR;
  policy.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::EXPLICIT_TONE_MAP;
  policy.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::HABLE;
  policy.desiredOutput = {};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  EXPECT_FALSE(manager
                   .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                    CRenderManager::PresentationRequestType::NORMAL, *reservation,
                                    policy)
                   .Accepted());
  EXPECT_EQ(renderer.submissionCalls, 0);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  EXPECT_TRUE(renderer.submittedColorOutput.has_value());

  // A renderer response alone is insufficient: without an exact current VIDEO_GUI application
  // request RenderManager must keep the unavailable-runtime result terminal.
  renderer.colorOutputStatus = KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  const auto invalidRetryReservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(invalidRetryReservation);
  const auto invalidRetry = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *invalidRetryReservation, policy);
  EXPECT_NE(invalidRetry.result,
            CRenderManager::PictureSubmissionResult::RUNTIME_TRANSITION_PENDING);
  EXPECT_EQ(renderer.submissionCalls, 0);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport,
     QualifiedPqPreparationPrecedesAcknowledgementAndRejectsStaleTimeline)
{
  auto applicationPolicy = CServiceBroker::GetAppComponents().GetComponent<
      CApplicationPresentationPolicy>();
  const auto previousGuiMode = applicationPolicy->GetGuiOutputMode();
  const auto previousContent = applicationPolicy->GetContentRequirement();
  struct RestoreApplicationPresentationPolicy
  {
    std::shared_ptr<CApplicationPresentationPolicy> policy;
    GuiOutputMode guiMode;
    KODI::WINDOWING::RuntimeContentRequirement content;
    ~RestoreApplicationPresentationPolicy()
    {
      (void)policy->SetGuiOutputMode(guiMode,
                                     KODI::WINDOWING::HDRGuiOutputCapability::SUPPORTED);
      (void)policy->SetContentRequirement(content);
    }
  } restore{applicationPolicy, previousGuiMode, previousContent};
  (void)applicationPolicy->SetGuiOutputMode(
      GuiOutputMode::SDR, KODI::WINDOWING::HDRGuiOutputCapability::SUPPORTED);
  (void)applicationPolicy->SetContentRequirement(KODI::WINDOWING::RuntimeContentRequirement::HDR);

  CDVDClock clock;
  clock.SetTimelineGeneration(3);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  std::vector<std::string> callOrder;
  CRecordingOutputCommandWinSystem winSystem;
  winSystem.callOrder = &callOrder;
  CScopedWinSystemRegistration registration(&winSystem);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.callOrder = &callOrder;
  renderer.colorOutputStatus = KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
  picture.identity = {2, 25, 3};
  picture.pts = 0.0;
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.classification =
      KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_8_1;
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  picture.sourceColorState.dolbyVision = KODI::VIDEO::DolbyVisionSourceDescription{
      8, 9, 1, true, false, KODI::VIDEO::DolbyVisionResidualRequirement::NONE,
      KODI::VIDEO::DolbyVisionBaseLayerCompatibility::HDR10_COMPATIBLE};
  picture.sourceColorState.dynamicMetadata.dolbyVisionRpu = {
      KODI::VIDEO::DynamicMetadataStatus::VALID, KODI::VIDEO::DynamicMetadataRole::PRIMARY,
      true, {0x19, 0x81, 0x03}};
  ASSERT_TRUE(picture.sourceColorState.IsStructurallyValid());
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SAFE_FALLBACK;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::SAFE_FALLBACK;
  policy.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::DIRECT_PRESENTATION;
  policy.reason = KODI::VIDEO::PolicyReason::DV_BASE_LAYER_FALLBACK;
  policy.processing = {};
  policy.processing.path = KODI::VIDEO::ProcessingPath::DIRECT;
  policy.processing.dolbyVisionReshape = KODI::VIDEO::DolbyVisionReshapeMode::OPTIONAL_SKIP;
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  policy.desiredOutput.outputSignal = {};
  KODI::VIDEO::OutputEnvironmentSnapshot outputEnvironment;
  outputEnvironment.rangeStatus = KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  outputEnvironment.range = KODI::VIDEO::OutputColorRange::FULL;
  outputEnvironment.displayGeneration = policy.displayGeneration;
  outputEnvironment.settingsGeneration = 1;
  policy.outputEnvironment = outputEnvironment;
  ASSERT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(picture.sourceColorState, policy),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT);

  manager.UpdateSourceLifetimeEpoch(picture.identity.epoch, "TEST_CONTENT_PUBLICATION");
  manager.PublishQualifiedRuntimeContentRequirement(picture, policy);
  ASSERT_EQ(winSystem.contentRequirementPublications.size(), 1U);
  const auto contentPublication = winSystem.contentRequirementPublications.front();
  EXPECT_EQ(contentPublication.requirement, KODI::WINDOWING::RuntimeContentRequirement::HDR);
  EXPECT_EQ(contentPublication.sourceEpoch, picture.identity.epoch);
  EXPECT_EQ(contentPublication.sourceSequence, picture.identity.sequence);
  EXPECT_EQ(contentPublication.timelineGeneration, picture.identity.timelineGeneration);
  EXPECT_EQ(contentPublication.rendererExecutionGeneration, renderer.ExecutionGeneration());
  EXPECT_TRUE(contentPublication.IsValid());
  EXPECT_TRUE(manager.IsRuntimeContentRequirementPublicationCurrent(contentPublication));

  auto staleContentPublication = contentPublication;
  ++staleContentPublication.rendererExecutionGeneration;
  EXPECT_FALSE(manager.IsRuntimeContentRequirementPublicationCurrent(staleContentPublication));

  volatile std::atomic_bool stop{false};
  auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation);
  const auto startupSourceIdentity = picture.identity;
  const auto startupPts = picture.pts;
  const auto first = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
  EXPECT_EQ(first.result,
            CRenderManager::PictureSubmissionResult::RUNTIME_PREPARATION_PENDING);
  EXPECT_EQ(renderer.submissionCalls, 0);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  ASSERT_EQ(winSystem.preparationRequests.size(), 1U);
  EXPECT_EQ(callOrder, (std::vector<std::string>{"PREPARE", "ACK"}));
  const auto request = winSystem.preparationRequests.front();
  ASSERT_TRUE(request.IsValid());
  ASSERT_TRUE(request.outputImageDescription);
  EXPECT_EQ(request.outputImageDescription->encoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);
  EXPECT_EQ(request.outputImageDescription->range, KODI::VIDEO::OutputColorRange::FULL);
  EXPECT_FALSE(request.outputImageDescription->staticMetadata.masteringDisplay);
  EXPECT_FALSE(request.outputImageDescription->staticMetadata.contentLight);
  EXPECT_TRUE(picture.sourceColorState.dynamicMetadata.dolbyVisionRpu.HasUsableDynamicMetadata());
  EXPECT_EQ(policy.processing.dolbyVisionReshape,
            KODI::VIDEO::DolbyVisionReshapeMode::OPTIONAL_SKIP);
  EXPECT_EQ(policy.processing.dynamicMetadata, KODI::VIDEO::DynamicMetadataMode::NONE);
  ASSERT_TRUE(renderer.submittedOutputImageDescription);
  EXPECT_TRUE(KODI::VIDEO::HasSameOutputImageDescriptionContract(
      *renderer.submittedOutputImageDescription, *request.outputImageDescription));
  EXPECT_EQ(request.sourceIdentity.epoch, picture.identity.epoch);
  EXPECT_EQ(request.sourceIdentity.sequence, picture.identity.sequence);
  EXPECT_EQ(request.sourceIdentity.timelineGeneration, picture.identity.timelineGeneration);
  EXPECT_EQ(request.applicationOutputRequest, applicationPolicy->CurrentRequest());
  EXPECT_NE(request.rendererLifecycleGeneration, 0U);
  EXPECT_EQ(request.rendererExecutionGeneration, renderer.ExecutionGeneration());
  EXPECT_EQ(request.rendererPolicyGeneration, policy.rendererGeneration);
  EXPECT_EQ(request.displayPolicyGeneration, policy.displayGeneration);
  EXPECT_EQ(request.settingsPolicyGeneration, policy.settingsGeneration);
  EXPECT_EQ(request.desiredEncoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
  EXPECT_EQ(request.desiredMode, KODI::VIDEO::VideoOutputMode::HDR_PQ);
  EXPECT_TRUE(manager.IsVideoOutputPreparationRequestCurrent(request));
  auto metadataChangedRequest = request;
  metadataChangedRequest.outputImageDescription->staticMetadata.contentLight =
      KODI::VIDEO::VideoContentLightMetadata{900, 300};
  EXPECT_FALSE(metadataChangedRequest.SameIntent(request));

  // The same retained picture first observes its newly published but not-yet-executable
  // candidate, then retries again after activation acknowledges the exact output. Neither step
  // changes the retained source identity or its zero PTS.
  renderer.colorOutputStatus =
      KODI::VIDEO::ColorOutputSignalSubmissionStatus::MATCHING_RUNTIME_PENDING;
  reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation);
  const auto candidatePending = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
  EXPECT_EQ(candidatePending.result,
            CRenderManager::PictureSubmissionResult::RUNTIME_TRANSITION_PENDING);
  EXPECT_EQ(renderer.submissionCalls, 0);
  EXPECT_EQ(picture.identity, startupSourceIdentity);
  EXPECT_DOUBLE_EQ(picture.pts, startupPts);

  renderer.colorOutputStatus = KODI::VIDEO::ColorOutputSignalSubmissionStatus::ACCEPTED;
  reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation);
  const auto retry = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
  EXPECT_TRUE(retry.Accepted());
  EXPECT_EQ(picture.identity, startupSourceIdentity);
  EXPECT_DOUBLE_EQ(picture.pts, startupPts);
  ASSERT_EQ(winSystem.preparationRequests.size(), 3U);
  EXPECT_EQ(winSystem.preparationRequests.back(), request);
  EXPECT_EQ(callOrder,
            (std::vector<std::string>{"PREPARE", "ACK", "PREPARE", "ACK", "PREPARE",
                                      "ACK"}));

  // Successive HDR pictures on the same stream/runtime/target continue sharing the first
  // preparation. Their exact frame identities differ, but that does not create new runtime
  // preparation generations.
  renderer.colorOutputStatus = KODI::VIDEO::ColorOutputSignalSubmissionStatus::REJECTED;
  const auto preparationSourceSequence = request.sourceIdentity.sequence;
  const auto requestsBeforeConsecutiveFrames = winSystem.preparationRequests.size();
  for (uint64_t sequence = picture.identity.sequence + 1;
       sequence <= preparationSourceSequence + 4; ++sequence)
  {
    picture.identity.sequence = sequence;
    auto nextReservation = manager.ReservePresentation(picture.identity);
    ASSERT_TRUE(nextReservation);
    const auto next = manager.AddVideoPicture(
        picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
        CRenderManager::PresentationRequestType::NORMAL, *nextReservation, policy);
    EXPECT_FALSE(next.Accepted());
    ASSERT_EQ(winSystem.preparationRequests.size(),
              requestsBeforeConsecutiveFrames + sequence - preparationSourceSequence);
    const auto& nextRequest = winSystem.preparationRequests.back();
    EXPECT_EQ(nextRequest.intentGeneration, request.intentGeneration);
    EXPECT_TRUE(nextRequest.SameIntent(request));
    EXPECT_NE(nextRequest.sourceIdentity.sequence, request.sourceIdentity.sequence);
    EXPECT_TRUE(manager.IsVideoOutputPreparationRequestCurrent(nextRequest));
    EXPECT_FALSE(manager.IsVideoOutputPreparationRequestCurrent(request));
  }

  winSystem.acceptVideoOutputPreparationRequests = false;
  picture.identity.sequence += 1;
  auto unqueuedReservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(unqueuedReservation);
  const auto unqueued = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *unqueuedReservation, policy);
  EXPECT_NE(unqueued.result,
            CRenderManager::PictureSubmissionResult::RUNTIME_PREPARATION_PENDING);

  clock.SetTimelineGeneration(4);
  EXPECT_FALSE(manager.IsVideoOutputPreparationRequestCurrent(request));
  manager.UpdateSourceLifetimeEpoch(picture.identity.epoch + 1, "TEST_SEEK_INVALIDATION");
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  EXPECT_EQ(renderer.submissionCalls, 1);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport,
     QualifiedSdrContentCanRequestIndependentPqOutputPreparation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  CRecordingOutputCommandWinSystem winSystem;
  winSystem.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  winSystem.displayQuery.capabilities.SetHDR10();
  winSystem.displayQuery.peakLuminanceNits = 1000.0F;
  winSystem.osHdrStatus = HDR_STATUS::HDR_ON;
  CScopedWinSystemRegistration registration(&winSystem);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.colorCapabilities.renderTargetMode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  VideoPicture picture;
  picture.sourceScanState = KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(picture.sourceScanState);
  picture.identity = {1, 420, 1};
  picture.sourceColorState =
      CTestRenderManagerFlushAccess::SourceState(KODI::VIDEO::VideoSourceClassification::SDR);
  picture.sourceColorState.encoding.primaries = AVCOL_PRI_BT709;
  picture.sourceColorState.encoding.transfer = AVCOL_TRC_BT709;
  picture.sourceColorState.encoding.matrix = AVCOL_SPC_BT709;
  picture.sourceColorState.encoding.range = KODI::VIDEO::VideoColorRange::LIMITED;
  picture.sourceColorState.encoding.chromaLocation = AVCHROMA_LOC_LEFT;
  picture.sourceColorState.layout.pixelStructure.organization =
      KODI::VIDEO::VideoSourcePixelOrganization::YUV;
  auto sourcePolicy = manager.ResolveColorPolicy(picture);
  sourcePolicy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  sourcePolicy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  sourcePolicy.processing = {};
  sourcePolicy.processing.path = KODI::VIDEO::ProcessingPath::DIRECT;
  sourcePolicy.desiredOutput = {};
  sourcePolicy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  sourcePolicy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  sourcePolicy.desiredOutput.outputSignal.decision =
      KODI::VIDEO::OutputStaticMetadataDecision::OMIT;
  sourcePolicy.outputEnvironment = KODI::VIDEO::OutputEnvironmentSnapshot{};
  sourcePolicy.outputEnvironment->rangeStatus =
      KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  sourcePolicy.outputEnvironment->range = KODI::VIDEO::OutputColorRange::FULL;
  sourcePolicy.outputEnvironment->displayGeneration = sourcePolicy.displayGeneration;
  sourcePolicy.outputEnvironment->settingsGeneration = 1;
  ASSERT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(picture.sourceColorState, sourcePolicy),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_DIRECT);
  ASSERT_EQ(sourcePolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::SDR_BT709);
  ASSERT_EQ(picture.sourceColorState.encoding.transfer, AVCOL_TRC_BT709);

  manager.UpdateSourceLifetimeEpoch(picture.identity.epoch, "TEST_SDR_TO_PQ_OUTPUT");
  manager.PublishQualifiedRuntimeContentRequirement(picture, sourcePolicy);
  ASSERT_EQ(winSystem.contentRequirementPublications.size(), 1U);
  const auto publication = winSystem.contentRequirementPublications.front();
  ASSERT_EQ(publication.requirement, KODI::WINDOWING::RuntimeContentRequirement::SDR);
  ASSERT_TRUE(manager.IsRuntimeContentRequirementPublicationCurrent(publication));

  const auto publishedSnapshots = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  ASSERT_TRUE(publishedSnapshots.hasOutputEnvironment);
  ASSERT_TRUE(publishedSnapshots.outputEnvironment.HasAuthoritativeGuiFacts());
  const auto& outputEnvironment = publishedSnapshots.outputEnvironment;
  const KODI::VIDEO::OutputImageDescriptionContract pqOutput{
      KODI::VIDEO::OutputSurfaceEncoding::PQ,
      KODI::VIDEO::OutputColorPrimaries::BT2020,
      KODI::VIDEO::OutputColorTransfer::PQ,
      *outputEnvironment.range,
      {}};
  KODI::VIDEO::VideoOutputColorState pqOutputState;
  pqOutputState.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  pqOutputState.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  pqOutputState.renderTarget.mode =
      KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  pqOutputState.renderTarget.peakLuminanceNits = 1000.0F;
  pqOutputState.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::ACTIVE_DISPLAY;
  pqOutputState.outputSignal.decision = KODI::VIDEO::OutputStaticMetadataDecision::OMIT;
  const KODI::WINDOWING::RuntimeOutputRequest applicationRequest{
      17, KODI::WINDOWING::RuntimeOutputDomain::HDR,
      KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  const auto preparation = manager.CreateVideoOutputPreparationRequestForOutput(
      publication, applicationRequest, outputEnvironment, pqOutputState, pqOutput);
  ASSERT_TRUE(preparation);
  ASSERT_TRUE(preparation->IsValid());
  EXPECT_EQ(preparation->sourceIdentity.epoch, picture.identity.epoch);
  EXPECT_EQ(preparation->sourceIdentity.sequence, picture.identity.sequence);
  EXPECT_EQ(preparation->sourceIdentity.timelineGeneration,
            picture.identity.timelineGeneration);
  EXPECT_EQ(preparation->rendererPolicyGeneration, publication.rendererPolicyGeneration);
  EXPECT_EQ(preparation->desiredEncoding, KODI::VIDEO::OutputEncoding::PQ_BT2020);
  EXPECT_EQ(preparation->desiredMode, KODI::VIDEO::VideoOutputMode::HDR_PQ);
  EXPECT_EQ(preparation->desiredOutputState.renderTarget.peakLuminanceNits, 1000.0F);
  ASSERT_TRUE(preparation->outputProcessingIntent);
  EXPECT_EQ(preparation->outputProcessingIntent->applicationRequest, applicationRequest);
  EXPECT_EQ(preparation->outputProcessingIntent->sourceRequirement, publication);
  EXPECT_EQ(preparation->outputProcessingIntent->outputEnvironment,
            outputEnvironment.Identity());
  EXPECT_EQ(preparation->outputProcessingIntent->guiReferenceWhiteNits,
            outputEnvironment.guiReferenceWhiteNits);
  EXPECT_EQ(preparation->outputProcessingIntent->guiReferenceWhiteProvenance,
            outputEnvironment.guiReferenceWhiteProvenance);
  EXPECT_EQ(preparation->outputProcessingIntent->preparationIntentGeneration,
            preparation->intentGeneration);
  ASSERT_TRUE(preparation->outputImageDescription);
  EXPECT_EQ(preparation->outputImageDescription->encoding,
            KODI::VIDEO::OutputSurfaceEncoding::PQ);
  EXPECT_EQ(preparation->outputImageDescription->primaries,
            KODI::VIDEO::OutputColorPrimaries::BT2020);
  EXPECT_FALSE(preparation->outputImageDescription->staticMetadata.masteringDisplay);
  EXPECT_FALSE(preparation->outputImageDescription->staticMetadata.contentLight);
  EXPECT_EQ(sourcePolicy.desiredOutput.encoding, KODI::VIDEO::OutputEncoding::SDR_BT709);
  EXPECT_EQ(picture.sourceColorState.encoding.transfer, AVCOL_TRC_BT709);
  EXPECT_TRUE(manager.IsVideoOutputPreparationRequestCurrent(*preparation));

  // The content publication remains a statement about the SDR source even
  // after the exact application request selects qualified SDR-to-PQ output.
  auto processedPolicy = sourcePolicy;
  processedPolicy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  processedPolicy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  processedPolicy.safeFallbackExecution = KODI::VIDEO::SafeFallbackExecution::NONE;
  processedPolicy.reason = KODI::VIDEO::PolicyReason::NONE;
  processedPolicy.processing = {};
  processedPolicy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  processedPolicy.processing.colorMap.mode =
      KODI::VIDEO::VideoColorMapMode::SDR_TO_PQ_REFERENCE_WHITE;
  processedPolicy.desiredOutput = pqOutputState;
  processedPolicy.outputEnvironment = outputEnvironment;
  processedPolicy.outputProcessingIntent = preparation->outputProcessingIntent;
  ASSERT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(picture.sourceColorState, processedPolicy),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_QUALIFIED);

  manager.PublishQualifiedRuntimeContentRequirement(picture, processedPolicy);
  EXPECT_EQ(winSystem.contentRequirementPublications.size(), 1U)
      << "choosing PQ for an SDR source must not republish the content requirement as HDR";
  EXPECT_EQ(winSystem.contentRequirementPublications.back().requirement,
            KODI::WINDOWING::RuntimeContentRequirement::SDR);

  ++picture.identity.sequence;
  manager.PublishQualifiedRuntimeContentRequirement(picture, processedPolicy);
  ASSERT_EQ(winSystem.contentRequirementPublications.size(), 2U)
      << "the semantic requirement stays SDR, but its source-qualified publication must advance "
         "so a later exact picture can receive its own preparation intent";
  const auto successorPublication = winSystem.contentRequirementPublications.back();
  EXPECT_EQ(successorPublication.requirement, KODI::WINDOWING::RuntimeContentRequirement::SDR);
  EXPECT_EQ(successorPublication.sourceEpoch, picture.identity.epoch);
  EXPECT_EQ(successorPublication.sourceSequence, picture.identity.sequence);
  EXPECT_EQ(successorPublication.timelineGeneration, picture.identity.timelineGeneration);
  EXPECT_NE(successorPublication.publicationGeneration, publication.publicationGeneration);
  EXPECT_FALSE(manager.IsRuntimeContentRequirementPublicationCurrent(publication));
  EXPECT_TRUE(manager.IsRuntimeContentRequirementPublicationCurrent(successorPublication));

  const auto successorPreparation = manager.CreateVideoOutputPreparationRequestForOutput(
      successorPublication, applicationRequest, outputEnvironment, pqOutputState, pqOutput);
  ASSERT_TRUE(successorPreparation);
  ASSERT_TRUE(successorPreparation->IsValid());
  EXPECT_EQ(successorPreparation->sourceIdentity, picture.identity);
  ASSERT_TRUE(successorPreparation->outputProcessingIntent);
  EXPECT_EQ(successorPreparation->outputProcessingIntent->sourceRequirement,
            successorPublication);
  EXPECT_TRUE(manager.IsVideoOutputPreparationRequestCurrent(*successorPreparation));

  // The same exact SDR source may instead request native SDR VIDEO_GUI output. This request has
  // no prepared image-description resource and carries the exact application request separately
  // from the SDR-to-PQ processing intent above.
  auto nativeSdrState = sourcePolicy.desiredOutput;
  nativeSdrState.renderTarget.mode = publishedSnapshots.renderer.renderTargetMode;
  const auto nativeSdrDescription = KODI::VIDEO::BuildOutputImageDescriptionPreparationContract(
      nativeSdrState, *outputEnvironment.range);
  ASSERT_TRUE(nativeSdrDescription);
  const KODI::WINDOWING::RuntimeOutputRequest nativeSdrApplicationRequest{
      18, KODI::WINDOWING::RuntimeOutputDomain::SDR,
      KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI};
  const auto nativeSdrPreparation = manager.CreateVideoOutputPreparationRequestForOutput(
      successorPublication, nativeSdrApplicationRequest, outputEnvironment, nativeSdrState,
      *nativeSdrDescription);
  ASSERT_TRUE(nativeSdrPreparation);
  ASSERT_TRUE(nativeSdrPreparation->IsValid());
  EXPECT_EQ(nativeSdrPreparation->desiredEncoding,
            KODI::VIDEO::OutputEncoding::SDR_BT709);
  EXPECT_EQ(nativeSdrPreparation->desiredMode, KODI::VIDEO::VideoOutputMode::SDR);
  EXPECT_EQ(nativeSdrPreparation->applicationOutputRequest,
            nativeSdrApplicationRequest);
  EXPECT_FALSE(nativeSdrPreparation->outputProcessingIntent);
  EXPECT_EQ(nativeSdrPreparation->outputImageDescription->encoding,
            KODI::VIDEO::OutputSurfaceEncoding::SDR);
  EXPECT_EQ(nativeSdrPreparation->outputImageDescription->primaries,
            KODI::VIDEO::OutputColorPrimaries::BT709);
  EXPECT_FALSE(nativeSdrPreparation->outputImageDescription->staticMetadata.masteringDisplay);
  EXPECT_FALSE(nativeSdrPreparation->outputImageDescription->staticMetadata.contentLight);

  ++picture.identity.sequence;
  manager.PublishQualifiedRuntimeContentRequirement(picture, sourcePolicy);
  const auto advancingPublication = winSystem.contentRequirementPublications.back();
  const auto advancingNativeSdrPreparation = manager.CreateVideoOutputPreparationRequestForOutput(
      advancingPublication, nativeSdrApplicationRequest, outputEnvironment, nativeSdrState,
      *nativeSdrDescription);
  ASSERT_TRUE(advancingNativeSdrPreparation);
  EXPECT_EQ(advancingNativeSdrPreparation->intentGeneration,
            nativeSdrPreparation->intentGeneration);
  EXPECT_TRUE(advancingNativeSdrPreparation->SameIntent(*nativeSdrPreparation));
  EXPECT_EQ(advancingNativeSdrPreparation->sourceIdentity, picture.identity);
  EXPECT_TRUE(advancingNativeSdrPreparation->IsValid());

  auto wrongApplicationDomain = *nativeSdrPreparation;
  wrongApplicationDomain.applicationOutputRequest->domain =
      KODI::WINDOWING::RuntimeOutputDomain::HDR;
  EXPECT_FALSE(wrongApplicationDomain.IsValid());
  auto wrongNativeDescription = *nativeSdrPreparation;
  wrongNativeDescription.outputImageDescription->encoding =
      KODI::VIDEO::OutputSurfaceEncoding::PQ;
  EXPECT_FALSE(wrongNativeDescription.IsValid());

  auto stale = publication;
  ++stale.settingsPolicyGeneration;
  EXPECT_FALSE(manager.CreateVideoOutputPreparationRequestForOutput(
      stale, applicationRequest, outputEnvironment, pqOutputState, pqOutput));
  auto invalidOutputState = pqOutputState;
  invalidOutputState.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  invalidOutputState.mode = KODI::VIDEO::VideoOutputMode::SDR;
  EXPECT_FALSE(manager.CreateVideoOutputPreparationRequestForOutput(
      publication, applicationRequest, outputEnvironment, invalidOutputState, pqOutput));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorTransport, RejectAndInconsistentOutcomesStopBeforeBackend)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 403, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState();
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::UNSUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::REJECT;
  policy.processing = {};
  policy.desiredOutput = {};
  auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  auto outcome = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::COLOR_POLICY_REJECTED);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  EXPECT_EQ(renderer.submissionCalls, 0);

  ++picture.identity.sequence;
  policy = manager.ResolveColorPolicy(picture);
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  outcome = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::INCONSISTENT_COLOR_POLICY);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  EXPECT_EQ(renderer.submissionCalls, 0);

  ++picture.identity.sequence;
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  // Keep this subcase focused on malformed qualified transport. The field-aware
  // boundary accepts explicit interlaced state; the Hable parameter must still
  // satisfy its exact processing contract before the backend can be called.
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(true, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.iFlags = DVP_FLAG_INTERLACED;
  policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  policy.processing.toneMap = KODI::VIDEO::ToneMapMode::HDR_TO_SDR;
  policy.processing.colorMap.mode = KODI::VIDEO::VideoColorMapMode::EXPLICIT_TONE_MAP;
  policy.processing.colorMap.toneMapMethod = KODI::VIDEO::VideoToneMapMethod::HABLE;
  policy.processing.colorMap.toneMapParameter = 1.25F;
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::SDR_BT709;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::SDR;
  reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  outcome = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
  // The instance-bound execution generation is now populated before
  // admission; this malformed qualified request is rejected at the explicit
  // qualified-execution boundary rather than reaching legacy submission.
  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::QUALIFIED_EXECUTION_REJECTED);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  EXPECT_EQ(renderer.submissionCalls, 0);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorState, AlternatingHdr10PlusPayloadsPreserveRendererAndPresentations)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);

  const auto populatePicture =
      [](VideoPicture& picture, uint64_t sequence, std::vector<uint8_t> payload)
  {
    picture.identity = {1, sequence, 1};
    picture.iWidth = 1920;
    picture.iHeight = 1080;
    picture.sourceScanState =
        KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
    picture.executionScanState =
        KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
            picture.sourceScanState);
    picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
        KODI::VIDEO::VideoSourceClassification::HDR10_PLUS);
    picture.sourceColorState.encoding.primaries = AVCOL_PRI_BT2020;
    picture.sourceColorState.encoding.transfer = AVCOL_TRC_SMPTE2084;
    picture.sourceColorState.encoding.matrix = AVCOL_SPC_BT2020_NCL;
    picture.sourceColorState.encoding.range = KODI::VIDEO::VideoColorRange::LIMITED;
    picture.sourceColorState.dynamicMetadata.hdr10Plus = {KODI::VIDEO::DynamicMetadataStatus::VALID,
                                                          KODI::VIDEO::DynamicMetadataRole::PRIMARY,
                                                          true, std::move(payload)};
  };

  VideoPicture first;
  VideoPicture second;
  populatePicture(first, 20, {1, 2, 3});
  populatePicture(second, 21, {4, 5, 6, 7});
  ASSERT_TRUE(first.sourceColorState.IsStructurallyValid());
  ASSERT_TRUE(second.sourceColorState.IsStructurallyValid());
  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, first, 0, 5);

  volatile std::atomic_bool stop{false};
  ASSERT_TRUE(manager.Configure(first, 0.0F, 0, 5));
  const auto firstReservation = manager.ReservePresentation(first.identity);
  ASSERT_TRUE(firstReservation.has_value());
  const auto firstPolicy = CTestRenderManagerFlushAccess::StaticHdrDirectFallbackPolicy(
      manager.ResolveColorPolicy(first));
  ASSERT_TRUE(manager
                  .AddVideoPicture(first, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL,
                                   *firstReservation, firstPolicy)
                  .Accepted());

  ASSERT_TRUE(manager.Configure(second, 0.0F, 0, 5));
  const auto secondReservation = manager.ReservePresentation(second.identity);
  ASSERT_TRUE(secondReservation.has_value());
  const auto secondPolicy = CTestRenderManagerFlushAccess::StaticHdrDirectFallbackPolicy(
      manager.ResolveColorPolicy(second));
  ASSERT_TRUE(manager
                  .AddVideoPicture(second, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL,
                                   *secondReservation, secondPolicy)
                  .Accepted());

  const auto firstQueued = CTestRenderManagerFlushAccess::Queued(manager, firstReservation->handle);
  const auto secondQueued =
      CTestRenderManagerFlushAccess::Queued(manager, secondReservation->handle);
  ASSERT_TRUE(firstQueued.has_value());
  ASSERT_TRUE(secondQueued.has_value());
  EXPECT_NE(firstQueued->handle, secondQueued->handle);
  EXPECT_TRUE(firstQueued->handle.HasGeneration());
  EXPECT_TRUE(secondQueued->handle.HasGeneration());
  EXPECT_EQ(firstQueued->sourceColorState.dynamicMetadata.hdr10Plus.payload,
            (std::vector<uint8_t>{1, 2, 3}));
  EXPECT_EQ(secondQueued->sourceColorState.dynamicMetadata.hdr10Plus.payload,
            (std::vector<uint8_t>{4, 5, 6, 7}));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::UsesRenderer(manager, &renderer));
  EXPECT_EQ(renderer.submissionCalls, 2);
  EXPECT_EQ(renderer.qualifiedSubmissionCalls, 0);
  EXPECT_FALSE(renderer.submittedColorRequest.has_value());
  EXPECT_EQ(renderer.configureCalls, 0);
  EXPECT_EQ(renderer.flushCalls, 0);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerReservation, InvalidPictureIdentityCancelsExactReservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const VideoPictureIdentity reservedIdentity{1, 71, 1};
  const auto reservation = manager.ReservePresentation(reservedIdentity);
  ASSERT_TRUE(reservation.has_value());
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));

  VideoPicture picture;
  ASSERT_FALSE(picture.identity.IsValid());

  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL, *reservation);

  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::INVALID_IDENTITY);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
  EXPECT_EQ(outcome.resources.logicalFreeSlots, 2U);
}

TEST(TestRenderManagerReservation, PictureIdentityMismatchCancelsExactReservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const VideoPictureIdentity reservedIdentity{1, 72, 1};
  const auto reservation = manager.ReservePresentation(reservedIdentity);
  ASSERT_TRUE(reservation.has_value());
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));

  VideoPicture picture;
  picture.identity = {1, 73, 1};

  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL, *reservation);

  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::STALE_RESERVATION);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
  EXPECT_EQ(outcome.resources.logicalFreeSlots, 2U);
}

TEST(TestRenderManagerColorState, InvalidSourceStateCancelsExactReservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  VideoPicture picture;
  picture.identity = {1, 8, 1};
  ASSERT_FALSE(picture.sourceColorState.IsStructurallyValid());
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL, *reservation);

  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::INVALID_SOURCE_COLOR_STATE);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
}

TEST(TestRenderManagerColorPolicySnapshots, RendererChangeRejectsStalePolicyAndRetrySucceeds)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);
  const uint64_t executionGeneration = renderer.ExecutionGeneration();
  ASSERT_NE(executionGeneration, 0U);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 301, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::SDR);
  const auto stalePolicy = manager.ResolveColorPolicy(picture);
  EXPECT_EQ(stalePolicy.execution,
            KODI::VIDEO::ColorExecutionDisposition::REJECT);
  EXPECT_EQ(stalePolicy.processing.path,
            KODI::VIDEO::ProcessingPath::NONE);
  EXPECT_EQ(stalePolicy.reason,
            KODI::VIDEO::PolicyReason::SOURCE_IMPORT_UNAVAILABLE);
  EXPECT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(
                picture.sourceColorState, stalePolicy),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_REJECT);
  const auto staleReservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(staleReservation.has_value());

  renderer.colorCapabilities.sourceImport =
      KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  const auto currentPolicy = manager.ResolveColorPolicy(picture);
  EXPECT_EQ(currentPolicy.execution,
            KODI::VIDEO::ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(currentPolicy.processing.path,
            KODI::VIDEO::ProcessingPath::DIRECT);
  EXPECT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(
                picture.sourceColorState, currentPolicy),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_DIRECT);
  EXPECT_EQ(currentPolicy.rendererGeneration, stalePolicy.rendererGeneration + 1);
  // Capability publication is a policy lifetime. It must not manufacture a
  // new renderer-instance execution lifetime for the same renderer object.
  EXPECT_EQ(renderer.ExecutionGeneration(), executionGeneration);
  EXPECT_EQ(currentPolicy.displayGeneration, stalePolicy.displayGeneration);
  EXPECT_EQ(currentPolicy.settingsGeneration, stalePolicy.settingsGeneration);

  volatile std::atomic_bool stop{false};
  const auto staleOutcome = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *staleReservation, stalePolicy);
  EXPECT_EQ(staleOutcome.result, CRenderManager::PictureSubmissionResult::STALE_COLOR_POLICY);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, staleReservation->handle.index));
  EXPECT_EQ(renderer.submissionCalls, 0);

  picture.identity.sequence++;
  const auto retryPolicy = manager.ResolveColorPolicy(picture);
  EXPECT_EQ(retryPolicy.execution,
            KODI::VIDEO::ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(retryPolicy.processing.path,
            KODI::VIDEO::ProcessingPath::DIRECT);
  EXPECT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(
                picture.sourceColorState, retryPolicy),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_DIRECT);
  EXPECT_EQ(retryPolicy.rendererGeneration, currentPolicy.rendererGeneration);
  const auto retryReservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(retryReservation.has_value());
  EXPECT_TRUE(manager
                  .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL,
                                   *retryReservation, retryPolicy)
                  .Accepted());
  EXPECT_EQ(renderer.submissionCalls, 1);
  EXPECT_EQ(renderer.configureCalls, 0);
  EXPECT_EQ(renderer.flushCalls, 0);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorPolicySnapshots, RendererCapabilitiesUseStateAuthorityBeforePublication)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 305, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::SDR);
  picture.sourceColorState.encoding.transfer = AVCOL_TRC_BT709;

  const auto withoutRenderer = manager.ResolveColorPolicy(picture);
  EXPECT_EQ(withoutRenderer.execution,
            KODI::VIDEO::ColorExecutionDisposition::REJECT);
  EXPECT_EQ(withoutRenderer.reason,
            KODI::VIDEO::PolicyReason::SOURCE_IMPORT_UNAVAILABLE);
  EXPECT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(
                picture.sourceColorState, withoutRenderer),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_REJECT);

  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE);
  renderer.colorCapabilities.sourceImport =
      KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  bool observedUnderStateAuthority{false};
  renderer.colorCapabilitiesObserver =
      [&]
      {
        observedUnderStateAuthority =
            CTestRenderManagerFlushAccess::
                StateLockHeldAndPresentationLockAvailable(manager);
      };
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto withRenderer = manager.ResolveColorPolicy(picture);
  EXPECT_TRUE(observedUnderStateAuthority);
  EXPECT_EQ(withRenderer.execution,
            KODI::VIDEO::ColorExecutionDisposition::DIRECT);
  EXPECT_EQ(withRenderer.processing.path,
            KODI::VIDEO::ProcessingPath::DIRECT);
  EXPECT_EQ(withRenderer.reason, KODI::VIDEO::PolicyReason::NONE);
  EXPECT_EQ(KODI::VIDEO::ValidateColorPolicyTransport(
                picture.sourceColorState, withRenderer),
            KODI::VIDEO::ColorPolicyTransportStatus::VALID_DIRECT);
  EXPECT_EQ(withRenderer.rendererGeneration,
            withoutRenderer.rendererGeneration + 1);
  EXPECT_EQ(withRenderer.displayGeneration,
            withoutRenderer.displayGeneration);
  EXPECT_EQ(withRenderer.settingsGeneration,
            withoutRenderer.settingsGeneration);

  const auto repeated = manager.ResolveColorPolicy(picture);
  EXPECT_EQ(repeated.rendererGeneration, withRenderer.rendererGeneration);
  EXPECT_EQ(repeated.displayGeneration, withRenderer.displayGeneration);
  EXPECT_EQ(repeated.settingsGeneration, withRenderer.settingsGeneration);
  EXPECT_EQ(repeated.execution,
            KODI::VIDEO::ColorExecutionDisposition::DIRECT);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorPolicySnapshots, IdenticalPublicationDoesNotRejectAdmission)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.colorCapabilities.sourceImport =
      KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 311, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::SDR);
  const auto policy = manager.ResolveColorPolicy(picture);
  const auto repeated = manager.ResolveColorPolicy(picture);
  EXPECT_EQ(repeated.rendererGeneration, policy.rendererGeneration);
  EXPECT_EQ(repeated.displayGeneration, policy.displayGeneration);
  EXPECT_EQ(repeated.settingsGeneration, policy.settingsGeneration);

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  volatile std::atomic_bool stop{false};
  EXPECT_TRUE(manager
                  .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL, *reservation,
                                   policy)
                  .Accepted());
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorPolicySnapshots, DisplayAndSettingsChangesRejectStalePolicies)
{
  CDVDClock clock;
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.colorCapabilities.sourceImport =
      KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.identity = {1, 321, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::SDR);
  const auto displayStalePolicy = manager.ResolveColorPolicy(picture);
  auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  auto candidate = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  candidate.display.pqBt2020 = !candidate.display.pqBt2020;
  const auto displayChanged =
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, candidate);
  EXPECT_EQ(displayChanged.display.generation, displayStalePolicy.displayGeneration + 1);

  volatile std::atomic_bool stop{false};
  EXPECT_EQ(manager
                .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                 CRenderManager::PresentationRequestType::NORMAL, *reservation,
                                 displayStalePolicy)
                .result,
            CRenderManager::PictureSubmissionResult::STALE_COLOR_POLICY);

  picture.identity.sequence++;
  const auto settingsStalePolicy = manager.ResolveColorPolicy(picture);
  reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  candidate = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  candidate.settings.rendererPreference =
      candidate.settings.rendererPreference == KODI::VIDEO::RendererPreference::AUTO
          ? KODI::VIDEO::RendererPreference::DIRECT
          : KODI::VIDEO::RendererPreference::AUTO;
  const auto settingsChanged =
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, candidate);
  EXPECT_EQ(settingsChanged.settings.generation, settingsStalePolicy.settingsGeneration + 1);
  EXPECT_EQ(manager
                .AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                 CRenderManager::PresentationRequestType::NORMAL, *reservation,
                                 settingsStalePolicy)
                .result,
            CRenderManager::PictureSubmissionResult::STALE_COLOR_POLICY);
  EXPECT_EQ(renderer.submissionCalls, 0);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerColorPolicySnapshots, InitialPublicationDoesNotRevokeOutputAuthority)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);

  const auto publication =
      CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, {});

  EXPECT_FALSE(publication.revocation);
  EXPECT_NE(publication.snapshots.renderer.generation, 0U);
  EXPECT_NE(publication.snapshots.display.generation, 0U);
  EXPECT_NE(publication.snapshots.settings.generation, 0U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowObservationGeneration(manager), 0U);
}

TEST(TestRenderManagerColorPolicySnapshots, RendererChangeRevokesCurrentOutputNotCurrentFrame)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = AuthorizeCurrentOutputForRevocationTest(manager, 701);

  auto candidate = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  candidate.renderer.sourceImport =
      candidate.renderer.sourceImport == KODI::VIDEO::SourceImportCapability::UNSUPPORTED
          ? KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE
          : KODI::VIDEO::SourceImportCapability::UNSUPPORTED;
  const auto publication =
      CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, candidate);

  ASSERT_TRUE(publication.revocation);
  EXPECT_EQ(publication.revocation->event, Event::COLOR_POLICY_CHANGE);
  EXPECT_EQ(publication.revocation->scopes,
            Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION |
                Scope::POLICY_QUALIFICATION);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));
  ASSERT_TRUE(publication.revocation->policyInputResult);
  EXPECT_EQ(publication.revocation->policyInputResult->outcome,
            KODI::VIDEO::VideoAuthorityTargetOutcome::NO_OBLIGATION);
  EXPECT_EQ(KODI::VIDEO::GetAuthorityTuple(
                CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager)),
            KODI::VIDEO::GetAuthorityTuple(publication.snapshots));
}

TEST(TestRenderManagerColorPolicySnapshots, DisplayChangeRevokesCurrentOutput)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  AuthorizeCurrentOutputForRevocationTest(manager, 702);

  auto candidate = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  candidate.display.pqBt2020 = !candidate.display.pqBt2020;
  const auto publication =
      CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, candidate);

  ASSERT_TRUE(publication.revocation);
  EXPECT_GT(publication.snapshots.display.generation, candidate.display.generation);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
}

TEST(TestRenderManagerColorPolicySnapshots, SettingsChangeRevokesCurrentOutput)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  AuthorizeCurrentOutputForRevocationTest(manager, 703);

  auto candidate = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  candidate.settings.rendererPreference =
      candidate.settings.rendererPreference == KODI::VIDEO::RendererPreference::AUTO
          ? KODI::VIDEO::RendererPreference::DIRECT
          : KODI::VIDEO::RendererPreference::AUTO;
  const auto publication =
      CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, candidate);

  ASSERT_TRUE(publication.revocation);
  EXPECT_GT(publication.snapshots.settings.generation, candidate.settings.generation);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
}

TEST(TestRenderManagerColorPolicySnapshots, IdenticalPublicationPreservesCurrentOutput)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  AuthorizeCurrentOutputForRevocationTest(manager, 704);
  const uint64_t observationGeneration =
      CTestRenderManagerFlushAccess::OutputShadowObservationGeneration(manager);

  const auto candidate = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  const auto publication =
      CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, candidate);

  EXPECT_FALSE(publication.revocation);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowObservationGeneration(manager),
            observationGeneration);
}

TEST(TestRenderManagerPolicyInputRevocation, LateComputedPolicyIsRejected100Times)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  for (int iteration = 0; iteration < 100; ++iteration)
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CTestRenderMsg renderMsg;
    CRenderManager manager(clock, &renderMsg);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
    CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                     RendererSubmissionCapacity::AVAILABLE);
    renderer.colorCapabilities.sourceImport =
        KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
    CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);
    VideoPicture picture;
    picture.identity = {1, static_cast<uint64_t>(1000 + iteration), 1};
    picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
        KODI::VIDEO::VideoSourceClassification::SDR);
    const auto policy = manager.ResolveColorPolicy(picture);
    const auto reservation = manager.ReservePresentation(picture.identity);
    ASSERT_TRUE(reservation);
    const auto result = manager.RevokePolicyInputSnapshotAuthority(
        {Event::COLOR_POLICY_CHANGE,
         Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION |
             Scope::POLICY_QUALIFICATION},
        {policy.rendererGeneration, policy.displayGeneration, policy.settingsGeneration});
    ASSERT_EQ(result.outcome, KODI::VIDEO::VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
    ASSERT_FALSE(result.cleanup);
    volatile std::atomic_bool stop{false};
    EXPECT_EQ(manager
                  .AddVideoPicture(picture, stop,
                                   EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL, *reservation,
                                   policy)
                  .result,
              CRenderManager::PictureSubmissionResult::STALE_COLOR_POLICY);
    EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
    EXPECT_EQ(renderer.submissionCalls, 0);
    CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
  }
}

TEST(TestRenderManagerPolicyInputRevocation, SupersededComputedPolicyIsRejected100Times)
{
  for (int iteration = 0; iteration < 100; ++iteration)
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CTestRenderMsg renderMsg;
    CRenderManager manager(clock, &renderMsg);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
    CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                     RendererSubmissionCapacity::AVAILABLE);
    renderer.colorCapabilities.sourceImport =
        KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
    CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);
    VideoPicture oldPicture;
    oldPicture.sourceScanState =
        KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
    oldPicture.executionScanState =
        KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
            oldPicture.sourceScanState);
    oldPicture.identity = {1, static_cast<uint64_t>(2000 + iteration * 2), 1};
    oldPicture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
        KODI::VIDEO::VideoSourceClassification::SDR);
    const auto oldPolicy = manager.ResolveColorPolicy(oldPicture);
    const auto oldReservation = manager.ReservePresentation(oldPicture.identity);
    ASSERT_TRUE(oldReservation);
    renderer.colorCapabilities.pqToneMapping = true;
    const auto newerPolicy = manager.ResolveColorPolicy(oldPicture);
    EXPECT_GT(newerPolicy.rendererGeneration, oldPolicy.rendererGeneration);
    volatile std::atomic_bool stop{false};
    EXPECT_EQ(manager
                  .AddVideoPicture(oldPicture, stop,
                                   EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                   CRenderManager::PresentationRequestType::NORMAL,
                                   *oldReservation, oldPolicy)
                  .result,
              CRenderManager::PictureSubmissionResult::STALE_COLOR_POLICY);
    VideoPicture newerPicture;
    newerPicture.sourceScanState =
        KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
    newerPicture.executionScanState =
        KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
            newerPicture.sourceScanState);
    newerPicture.identity = oldPicture.identity;
    newerPicture.identity.sequence++;
    newerPicture.sourceColorState = oldPicture.sourceColorState;
    const auto newerReservation = manager.ReservePresentation(newerPicture.identity);
    ASSERT_TRUE(newerReservation);
    EXPECT_TRUE(manager
                    .AddVideoPicture(newerPicture, stop,
                                     EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                                     CRenderManager::PresentationRequestType::NORMAL,
                                     *newerReservation, newerPolicy)
                    .Accepted());
    CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
  }
}

TEST(TestRenderManagerPolicyInputRevocation, AdmittedFrameValuesAndOtherAuthoritiesAreUnchanged)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  const auto snapshots = CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, {});
  auto policy = CTestRenderManagerFlushAccess::OutputPolicy();
  policy.rendererGeneration = snapshots.renderer.generation;
  policy.displayGeneration = snapshots.display.generation;
  policy.settingsGeneration = snapshots.settings.generation;
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(
      1, 4001, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(
      2, 4002, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  const auto retiring = CTestRenderManagerFlushAccess::MakeFrame(
      3, 4003, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetRetiring(manager, retiring);
  const auto shadowBefore = CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager);
  const auto collectorBefore =
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager);
  const auto result = manager.RevokePolicyInputSnapshotAuthority(
      {Event::OWNERSHIP_CONTAINMENT,
       Scope::PRESENTATION | Scope::ADMISSION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
           Scope::PLATFORM_PREPARATION},
      KODI::VIDEO::GetAuthorityTuple(snapshots));
  EXPECT_EQ(result.outcome, KODI::VIDEO::VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  const auto queuedAfter = CTestRenderManagerFlushAccess::Queued(manager, queued.handle);
  const auto currentAfter = CTestRenderManagerFlushAccess::Current(manager, current.handle);
  const auto retiringAfter = CTestRenderManagerFlushAccess::Retiring(manager, retiring.handle);
  ASSERT_TRUE(queuedAfter);
  ASSERT_TRUE(currentAfter);
  ASSERT_TRUE(retiringAfter);
  for (const auto& stored : {*queuedAfter, *currentAfter, *retiringAfter})
  {
    EXPECT_EQ(stored.colorPolicy.rendererGeneration, policy.rendererGeneration);
    EXPECT_EQ(stored.colorPolicy.displayGeneration, policy.displayGeneration);
    EXPECT_EQ(stored.colorPolicy.settingsGeneration, policy.settingsGeneration);
    EXPECT_EQ(stored.colorPolicy.execution, policy.execution);
  }
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), shadowBefore);
  EXPECT_EQ(CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager),
            collectorBefore);
}

TEST(TestRenderManagerColorState, OpaqueAndUnknownStatesRemainTransportable)
{
  const auto unknown = CTestRenderManagerFlushAccess::SourceState();
  const auto opaque = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::UNKNOWN,
      KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE);
  ASSERT_TRUE(unknown.IsStructurallyValid());
  ASSERT_TRUE(opaque.IsStructurallyValid());

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto unknownFrame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 9, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, unknown);
  const auto opaqueFrame = CTestRenderManagerFlushAccess::MakeFrame(
      2, 10, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, opaque);
  CTestRenderManagerFlushAccess::SetCurrent(manager, unknownFrame);
  CTestRenderManagerFlushAccess::SetQueued(manager, opaqueFrame);

  EXPECT_TRUE(KODI::VIDEO::HasSameSemanticSourceState(
      CTestRenderManagerFlushAccess::Current(manager).sourceColorState, unknown));
  EXPECT_TRUE(KODI::VIDEO::HasSameSemanticSourceState(
      CTestRenderManagerFlushAccess::Queued(manager, opaqueFrame.handle)->sourceColorState,
      opaque));
}

TEST(TestRenderManagerColorState, ResetRetainsPayloadUntilTerminalRelease)
{
  auto source = CTestRenderManagerFlushAccess::SourceState();
  source.dynamicMetadata.hdr10Plus = {KODI::VIDEO::DynamicMetadataStatus::UNSUPPORTED,
                                      KODI::VIDEO::DynamicMetadataRole::SECONDARY_DIAGNOSTIC,
                                      true,
                                      {5, 6, 7}};
  ASSERT_TRUE(source.IsStructurallyValid());

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 11, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::RECOVERY, source);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  manager.ResetPresentation();
  const auto retiring = CTestRenderManagerFlushAccess::Retiring(manager, frame.handle);
  ASSERT_TRUE(retiring.has_value());
  EXPECT_TRUE(KODI::VIDEO::HasSameSemanticSourceState(retiring->sourceColorState, source));
  EXPECT_EQ(retiring->request, CRenderManager::PresentationRequestType::RECOVERY);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, *retiring));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
}

TEST(TestRenderManagerColorState, StaleAccessorAndCompletionCannotAlterNewPayload)
{
  auto oldSource = CTestRenderManagerFlushAccess::SourceState();
  auto newSource = oldSource;
  newSource.layout.decodedWidth = 3840;
  newSource.layout.visibleWidth = 3840;
  newSource.layout.codedWidth = 3840;

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto oldFrame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 12, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, oldSource);
  const auto newFrame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 13, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, newSource);
  CTestRenderManagerFlushAccess::SetRetiring(manager, newFrame);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::Retiring(manager, oldFrame.handle).has_value());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, oldFrame));
  const auto current = CTestRenderManagerFlushAccess::Retiring(manager, newFrame.handle);
  ASSERT_TRUE(current.has_value());
  EXPECT_TRUE(KODI::VIDEO::HasSameSemanticSourceState(current->sourceColorState, newSource));
}

TEST(TestRenderManagerFlush, FrameRevocationTransactionsUseExactEventsAndScopes)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto reset = CTestRenderManagerFlushAccess::PreparePresentationReset(manager);
  ASSERT_TRUE(reset);
  EXPECT_EQ(reset->event, Event::PRESENTATION_RESET);
  EXPECT_EQ(reset->scopes,
            Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
                Scope::PLATFORM_PREPARATION);
  EXPECT_EQ(reset->retirementReason, RendererRetirementReason::PRESENTATION_RESET);

  const auto timeline = CTestRenderManagerFlushAccess::PrepareRendererFlush(
      manager, RenderFlushReason::TIMELINE_INVALIDATION);
  ASSERT_TRUE(timeline);
  EXPECT_EQ(timeline->event, Event::TIMELINE_INVALIDATION);
  EXPECT_EQ(timeline->scopes,
            Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
                Scope::PLATFORM_PREPARATION);
  EXPECT_EQ(timeline->retirementReason, RendererRetirementReason::TIMELINE_INVALIDATION);

  const auto reconfigure = CTestRenderManagerFlushAccess::PrepareRendererFlush(
      manager, RenderFlushReason::RECONFIGURE);
  ASSERT_TRUE(reconfigure);
  EXPECT_EQ(reconfigure->event, Event::RENDERER_RECONFIGURE);
  EXPECT_EQ(reconfigure->scopes,
            Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
                Scope::PLATFORM_PREPARATION | Scope::POLICY_QUALIFICATION);
  EXPECT_EQ(reconfigure->retirementReason, RendererRetirementReason::RENDERER_RECONFIGURE);

  const auto shutdown =
      CTestRenderManagerFlushAccess::PrepareRendererFlush(manager, RenderFlushReason::SHUTDOWN);
  ASSERT_TRUE(shutdown);
  EXPECT_EQ(shutdown->event, Event::SHUTDOWN);
  EXPECT_EQ(shutdown->scopes,
            Scope::ADMISSION | Scope::PRESENTATION | Scope::CURRENT_OUTPUT |
                Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION);
  EXPECT_EQ(shutdown->retirementReason, RendererRetirementReason::SHUTDOWN);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AdmissionOpen(manager));
}

TEST(TestRenderManagerFlush, VulkanTimelineFlushRequalifiesOutputAndShutdownAloneDiscards)
{
  using KODI::VIDEO::CurrentOutputInvalidationMode;

  CRecordingOutputCommandWinSystem winSystem;
  winSystem.platformPresentationActivation = true;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);

  CDVDClock timelineClock;
  CRenderManager timelineManager(timelineClock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(timelineManager, 3);
  KODI::VIDEO::VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus =
      KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = KODI::VIDEO::OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus =
      KODI::VIDEO::OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      KODI::VIDEO::GuiReferenceWhiteProvenance::USER_POLICY;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishColorSnapshots(timelineManager, snapshots)
                  .outputEnvironment.HasAuthoritativeGuiFacts());
  const auto timelineCommand =
      CTestRenderManagerFlushAccess::IdleSdrAuthorization(timelineManager);
  ASSERT_TRUE(timelineCommand);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputCommand(timelineManager,
                                                                  *timelineCommand));
  const auto timelineFlush =
      CTestRenderManagerFlushAccess::PrepareRendererFlushAndCaptureMailboxEvent(
          timelineManager, RenderFlushReason::TIMELINE_INVALIDATION);
  ASSERT_TRUE(timelineFlush.execution);
  const auto timelineEvent = timelineFlush.event;
  ASSERT_TRUE(timelineEvent);
  EXPECT_EQ(timelineEvent->type, KODI::VIDEO::CurrentOutputMailboxEventType::INVALIDATION);
  EXPECT_EQ(timelineEvent->invalidationMode,
            CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputMailboxEvent(timelineManager));

  CDVDClock shutdownClock;
  CRenderManager shutdownManager(shutdownClock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(shutdownManager, 3);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishColorSnapshots(shutdownManager, snapshots)
                  .outputEnvironment.HasAuthoritativeGuiFacts());
  const auto shutdownCommand =
      CTestRenderManagerFlushAccess::IdleSdrAuthorization(shutdownManager);
  ASSERT_TRUE(shutdownCommand);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputCommand(shutdownManager,
                                                                  *shutdownCommand));
  const auto shutdownFlush =
      CTestRenderManagerFlushAccess::PrepareRendererFlushAndCaptureMailboxEvent(
          shutdownManager, RenderFlushReason::SHUTDOWN);
  ASSERT_TRUE(shutdownFlush.execution);
  const auto shutdownEvent = shutdownFlush.event;
  ASSERT_TRUE(shutdownEvent);
  EXPECT_EQ(shutdownEvent->type, KODI::VIDEO::CurrentOutputMailboxEventType::INVALIDATION);
  EXPECT_EQ(shutdownEvent->invalidationMode, CurrentOutputInvalidationMode::DISCARD_COORDINATOR);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputMailboxEvent(shutdownManager));
}

TEST(TestRenderManagerPolicyInputRevocation, DirectReconfigureAndShutdownPathsReturnTypedResults)
{
  CDVDClock clock;
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  CRenderManager manager(clock, nullptr);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  struct RendererReset
  {
    CRenderManager& manager;
    ~RendererReset()
    {
      static_cast<void>(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
    }
  } rendererReset{manager};

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto first = CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, {});
  const auto reconfigure =
      CTestRenderManagerFlushAccess::PrepareRendererFlush(manager, RenderFlushReason::RECONFIGURE);
  ASSERT_TRUE(reconfigure);
  ASSERT_TRUE(reconfigure->policyInputResult);
  EXPECT_EQ(reconfigure->policyInputResult->outcome,
            KODI::VIDEO::VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_FALSE(reconfigure->policyInputResult->cleanup);
  const auto newer = CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, {});
  EXPECT_GT(newer.renderer.generation, first.renderer.generation);
  EXPECT_GT(newer.display.generation, first.display.generation);
  EXPECT_GT(newer.settings.generation, first.settings.generation);
  const auto shutdown =
      CTestRenderManagerFlushAccess::PrepareRendererFlush(manager, RenderFlushReason::SHUTDOWN);
  ASSERT_TRUE(shutdown);
  ASSERT_TRUE(shutdown->policyInputResult);
  EXPECT_EQ(shutdown->policyInputResult->outcome,
            KODI::VIDEO::VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_FALSE(shutdown->policyInputResult->cleanup);
}

TEST(TestRenderManagerOwnershipValidation, ContainmentUsesExactRevocationTransaction)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto containment = CTestRenderManagerFlushAccess::ContainOwnership(manager);

  ASSERT_TRUE(containment);
  EXPECT_EQ(containment->event, Event::OWNERSHIP_CONTAINMENT);
  EXPECT_EQ(containment->scopes,
            Scope::ADMISSION | Scope::PRESENTATION | Scope::CURRENT_OUTPUT |
                Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION);
  EXPECT_EQ(containment->retirementReason, RendererRetirementReason::OWNERSHIP_CONTAINMENT);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AdmissionOpen(manager));
}

TEST(TestRenderManagerFlush, CallerRetainedRetirementBypassesBackendRelease)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 10, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::CALLER_RETAINED);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  manager.FrameMove();

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_TRUE(renderer.releasedHandles.empty());
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, LogicalRetirementNotifiesExactHandleAndReasonOnce)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE,
                                   RendererSubmissionDisposition::CALLER_RETAINED);

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 10, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::CALLER_RETAINED);

  CTestRenderManagerFlushAccess::SetQueued(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::PRESENTATION_RESET));

  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));

  manager.FrameMove();

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);
  EXPECT_EQ(renderer.retirementNotifications[0].reason,
            RendererRetirementReason::PRESENTATION_RESET);

  EXPECT_TRUE(renderer.releasedHandles.empty());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(
      manager, frame.handle.index));

  // Terminal completion removed the lifetime, so another frame move cannot
  // duplicate the logical renderer notification.
  manager.FrameMove();

  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_TRUE(renderer.releasedHandles.empty());

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, CallerRetainedFlushDoesNotRequireGpuCompletion)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 11, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::CALLER_RETAINED);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult incomplete;
  incomplete.slots.push_back(MakeFlushSlot(1, 11, false, false, false, RendererReleaseStatus::PENDING));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, incomplete);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerFlush, PhysicalReconciliationDoesNotRepeatLogicalRevocation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE,
                                   RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager,
      CTestRenderManagerFlushAccess::OutputPreparation(
          KODI::VIDEO::OutputEncoding::SDR_BT709));

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 14, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(),
      CTestRenderManagerFlushAccess::OutputPolicy(
          KODI::VIDEO::OutputEncoding::SDR_BT709),
      RendererSubmissionDisposition::BACKEND_RETAINED);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
          manager, frame, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));

  const uint64_t before =
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager);
  RendererFlushResult pending;
  pending.slots.push_back(
      MakeFlushSlot(1, 14, false, false, false, RendererReleaseStatus::PENDING));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, pending);
  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);
  const uint64_t afterRevocation =
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager);

  EXPECT_EQ(afterRevocation, before + 1);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager, pending);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager),
            afterRevocation);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);

  RendererFlushResult released;
  released.slots.push_back(
      MakeFlushSlot(1, 14, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager, released);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager),
            afterRevocation);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, FlushCompletionBeforeRetirementNotificationIsRetained)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 466, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::PRESENTATION_RESET));

  RendererFlushResult released;
  released.slots.push_back(
      MakeFlushSlot(1, 466, false, false, false,
                    RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager, released);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::PhysicallyCompletedGeneration(
                manager, frame.handle.index),
            frame.handle.generation);

  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_TRUE(renderer.releasedHandles.empty());
  EXPECT_EQ(CTestRenderManagerFlushAccess::PhysicallyCompletedGeneration(
                manager, frame.handle.index),
            0U);

  manager.FrameMove();
  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_TRUE(renderer.releasedHandles.empty());

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, StaleRetirementAcknowledgementRemainsPending)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.retirementNotificationStatus =
      RendererRetirementNotificationStatus::STALE_HANDLE;

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 4671);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::PRESENTATION_RESET));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));
  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, MissingRetirementAcknowledgementRemainsPending)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.retirementNotificationStatus =
      RendererRetirementNotificationStatus::MISSING_HANDLE;

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 4672);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::PRESENTATION_RESET));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));
  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, ContextUnavailableRetirementAcknowledgementRemainsPending)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.retirementNotificationStatus =
      RendererRetirementNotificationStatus::CONTEXT_UNAVAILABLE;

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 4673);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::PRESENTATION_RESET));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));
  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, RetirementNotificationBeforeFlushCompletionReleasesExactlyOnce)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 467, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::RENDERER_RECONFIGURE));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));

  RendererFlushResult released;
  released.slots.push_back(
      MakeFlushSlot(1, 467, false, false, false,
                    RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager, released);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);

  CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager, released);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);
}

TEST(TestRenderManagerFlush, FlushCompletionEvidenceIsGenerationQualifiedAndResetOnReuse)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 468, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::SetCurrent(manager, first);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, first, RendererRetirementReason::RENDERER_RECONFIGURE));

  RendererFlushResult wrongGeneration;
  wrongGeneration.slots.push_back(
      MakeFlushSlot(1, 469, false, false, false,
                    RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::CompleteFlushRetirements(
      manager, wrongGeneration);
  EXPECT_EQ(CTestRenderManagerFlushAccess::PhysicallyCompletedGeneration(
                manager, first.handle.index),
            0U);

  RendererFlushResult firstReleased;
  firstReleased.slots.push_back(
      MakeFlushSlot(1, 468, false, false, false,
                    RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager,
                                                          firstReleased);
  EXPECT_EQ(CTestRenderManagerFlushAccess::PhysicallyCompletedGeneration(
                manager, first.handle.index),
            first.handle.generation);
  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, first.handle.index));

  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      1, 469, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::BACKEND_RETAINED);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::ReserveModelFrame(manager, second));
  EXPECT_EQ(CTestRenderManagerFlushAccess::PhysicallyCompletedGeneration(
                manager, second.handle.index),
            0U);
}

TEST(TestRenderManagerFlush, NonTerminalFlushStatusesDoNotRecordPhysicalCompletion)
{
  const std::array statuses{
      RendererReleaseStatus::PENDING,
      RendererReleaseStatus::STALE_HANDLE,
      RendererReleaseStatus::INVALID_HANDLE,
      RendererReleaseStatus::SYNC_ERROR,
      RendererReleaseStatus::BACKEND_ERROR};

  for (const RendererReleaseStatus status : statuses)
  {
    CDVDClock clock;
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
    const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
        1, 470, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
        CRenderManager::PresentationRequestType::NORMAL,
        CTestRenderManagerFlushAccess::SourceState(), {},
        RendererSubmissionDisposition::BACKEND_RETAINED);
    CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
    ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
        manager, frame, RendererRetirementReason::RENDERER_RECONFIGURE));

    RendererFlushResult result;
    result.slots.push_back(
        MakeFlushSlot(1, 470, false, false, false, status));
    CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager, result);

    EXPECT_TRUE(
        CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
    EXPECT_EQ(CTestRenderManagerFlushAccess::PhysicallyCompletedGeneration(
                  manager, frame.handle.index),
              0U);
  }
}

TEST(TestRenderManagerFlush, IncompletePhysicalReleaseRemainsRetiring)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 11);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult result;
  result.slots.push_back(MakeFlushSlot(1, 11, false, false, false, RendererReleaseStatus::PENDING));
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::TIMELINE_INVALIDATION}, result);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerFlush, BoundedPhysicalCompletionFreesRetiringGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 12);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult incomplete;
  incomplete.slots.push_back(MakeFlushSlot(1, 12, false, false, false, RendererReleaseStatus::PENDING));
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::TIMELINE_INVALIDATION},
                                       incomplete);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  RendererFlushResult complete;
  complete.slots.push_back(MakeFlushSlot(1, 12, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::TIMELINE_INVALIDATION},
                                       complete);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerFlush, GlobalGpuIdleCannotCompleteUnreportedRetiringGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 13);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult globalIdle;
  globalIdle.gpuIdle = true;

  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, globalIdle);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  RendererFlushResult exactCompletion;
  exactCompletion.gpuIdle = true;
  exactCompletion.slots.push_back(MakeFlushSlot(1, 13, false, false, false, RendererReleaseStatus::RELEASED));

  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, exactCompletion);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerFlush, GlobalGpuIdleCannotCompleteGenerationOmittedFromPartialResult)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto first = CTestRenderManagerFlushAccess::MakeFrame(1, 41);
  const auto second = CTestRenderManagerFlushAccess::MakeFrame(2, 42);
  CTestRenderManagerFlushAccess::SetRetiring(manager, first);
  CTestRenderManagerFlushAccess::SetRetiring(manager, second);

  RendererFlushResult partial;
  partial.gpuIdle = true;
  partial.slots.push_back(MakeFlushSlot(1, 41, false, false, false, RendererReleaseStatus::RELEASED));

  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, partial);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, first.handle.index));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, second.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsFree(manager, second.handle.index));

  RendererFlushResult secondCompletion;
  secondCompletion.slots.push_back(MakeFlushSlot(2, 42, false, false, false, RendererReleaseStatus::RELEASED));

  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, secondCompletion);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, second.handle.index));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerFlush, RepeatedFailedPresentationsRetainTerminalProgress)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, VideoPicture{}, 0, 3);

  for (uint64_t generation = 1; generation <= 5; ++generation)
  {
    const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, generation);
    CTestRenderManagerFlushAccess::SetRetiring(manager, frame);
    manager.FrameMove();
    EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
    ASSERT_FALSE(renderer.releasedHandles.empty());
    EXPECT_EQ(renderer.releasedHandles.back(), frame.handle);
  }

  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, TerminalReleaseIsNotPolledAgain)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame =
      CTestRenderManagerFlushAccess::MakeFrame(1, 76);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  manager.FrameMove();

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  ASSERT_EQ(renderer.releasedHandles.size(), 1U);
  EXPECT_EQ(renderer.releasedHandles[0], frame.handle);

  // Once exact terminal completion has removed the retirement lifetime,
  // subsequent polling must not ask the renderer to release it again.
  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(renderer.releasedHandles.size(), 1U);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, PendingRetirementCompletesOnlyAfterBackendAcknowledgement)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.releaseStatuses = {RendererReleaseStatus::PENDING, RendererReleaseStatus::RELEASED};
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, VideoPicture{}, 0, 3);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 77);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  manager.FrameMove();
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  manager.FrameMove();
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_EQ(renderer.releasedHandles.size(), 2U);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, PendingOperationReleaseRetainsExactHandleUntilOwnerRetry)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.releaseStatuses = {RendererReleaseStatus::PENDING_OPERATION,
                              RendererReleaseStatus::RELEASED};
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, VideoPicture{}, 0, 3);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 7701);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  manager.FrameMove();
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  ASSERT_EQ(renderer.releasedHandles.size(), 1U);
  EXPECT_EQ(renderer.releasedHandles.front(), frame.handle);

  manager.FrameMove();
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  ASSERT_EQ(renderer.releasedHandles.size(), 2U);
  EXPECT_EQ(renderer.releasedHandles.back(), frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, OperationBusyRetirementNotificationRemainsOwnedUntilRetry)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.retirementNotificationStatus =
      RendererRetirementNotificationStatus::OPERATION_BUSY;

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 7702);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::PRESENTATION_RESET));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));
  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications.front().handle, frame.handle);

  renderer.retirementNotificationStatus = RendererRetirementNotificationStatus::ACCEPTED;
  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));
  ASSERT_EQ(renderer.retirementNotifications.size(), 2U);
  EXPECT_EQ(renderer.retirementNotifications.back().handle, frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, SynchronizationErrorDoesNotCompleteRetirement)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.releaseStatuses = {
      RendererReleaseStatus::SYNC_ERROR,
      RendererReleaseStatus::RELEASED};

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 78);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  // Synchronization failure cannot establish physical completion for this
  // exact handle. The frame therefore remains logically RETIRING.
  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  // Only exact terminal physical completion may return the slot to FREE.
  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  ASSERT_EQ(renderer.releasedHandles.size(), 2U);
  EXPECT_EQ(renderer.releasedHandles[0], frame.handle);
  EXPECT_EQ(renderer.releasedHandles[1], frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, StaleReleaseDoesNotCompleteRetirement)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.releaseStatuses = {
      RendererReleaseStatus::STALE_HANDLE,
      RendererReleaseStatus::RELEASED};

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 79);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  ASSERT_EQ(renderer.releasedHandles.size(), 2U);
  EXPECT_EQ(renderer.releasedHandles[0], frame.handle);
  EXPECT_EQ(renderer.releasedHandles[1], frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, InvalidReleaseHandleDoesNotCompleteRetirement)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.releaseStatuses = {
      RendererReleaseStatus::INVALID_HANDLE,
      RendererReleaseStatus::RELEASED};

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 80);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  ASSERT_EQ(renderer.releasedHandles.size(), 2U);
  EXPECT_EQ(renderer.releasedHandles[0], frame.handle);
  EXPECT_EQ(renderer.releasedHandles[1], frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, BackendErrorDoesNotCompleteRetirement)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.releaseStatuses = {
      RendererReleaseStatus::BACKEND_ERROR,
      RendererReleaseStatus::RELEASED};

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 81);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  manager.FrameMove();

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  ASSERT_EQ(renderer.releasedHandles.size(), 2U);
  EXPECT_EQ(renderer.releasedHandles[0], frame.handle);
  EXPECT_EQ(renderer.releasedHandles[1], frame.handle);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, FlushSynchronizationErrorDoesNotCompleteRetirement)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 82);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult result;
  result.slots.push_back(
      MakeFlushSlot(1, 82, false, false, false,
                    RendererReleaseStatus::SYNC_ERROR));

  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, result);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
}

TEST(TestRenderManagerFlush, FlushBackendErrorDoesNotCompleteRetirement)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 83);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult result;
  result.backendError = true;
  result.slots.push_back(
      MakeFlushSlot(1, 83, false, false, false,
                    RendererReleaseStatus::BACKEND_ERROR));

  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, result);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
}

TEST(TestRenderManagerFlush, TimelineInvalidationRetiresLogicalOwnersWhileAllocationIsReusable)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);

  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(1, 20);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(2, 21);
  const auto past = CTestRenderManagerFlushAccess::MakeFrame(3, 22);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetPast(manager, past);

  RendererFlushResult result;
  result.buffersPreserved = true;
  result.slots.push_back(MakeFlushSlot(1, 20, true, true, true, RendererReleaseStatus::PENDING, true));
  result.slots.push_back(MakeFlushSlot(2, 21, true, true, true, RendererReleaseStatus::PENDING, true));
  result.slots.push_back(MakeFlushSlot(3, 22, true, true, true, RendererReleaseStatus::PENDING, true));
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::TIMELINE_INVALIDATION}, result);

  EXPECT_TRUE(RenderFlushRequest{RenderFlushReason::TIMELINE_INVALIDATION}.AllowsBufferReuse());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, queued.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, past.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 3);
}

TEST(TestRenderManagerFlush, ReconfigureRetiresOwnersAndRequiresPhysicalCompletion)
{
  CDVDClock clock;
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 25);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  RendererFlushResult result;
  result.slots.push_back(MakeFlushSlot(1, 25, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::RECONFIGURE}, result);

  EXPECT_FALSE(RenderFlushRequest{RenderFlushReason::RECONFIGURE}.AllowsBufferReuse());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, current.handle));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, current.handle);
  EXPECT_EQ(renderer.retirementNotifications[0].reason,
            RendererRetirementReason::RENDERER_RECONFIGURE);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_TRUE(renderer.releasedHandles.empty());

  // Reconciliation is idempotent after the retained exact completion and
  // retirement notification have jointly completed the lifetime.
  CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager, result);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, ShutdownClosesAdmissionAndReconcilesAllOwners)
{
  CDVDClock clock;
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 27);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  RendererFlushResult result;
  result.slots.push_back(MakeFlushSlot(1, 27, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::SHUTDOWN}, result);

  EXPECT_FALSE(RenderFlushRequest{RenderFlushReason::SHUTDOWN}.AllowsBufferReuse());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasPresentationReferences(manager));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, current.handle));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, current.handle);
  EXPECT_EQ(renderer.retirementNotifications[0].reason,
            RendererRetirementReason::SHUTDOWN);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_TRUE(renderer.releasedHandles.empty());

  CTestRenderManagerFlushAccess::CompleteFlushRetirements(manager, result);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_FALSE(manager.ReservePresentation({1, 28, 1}).has_value());

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerFlush, CompletionForStaleGenerationDoesNotReleaseCurrentOwner)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 31);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult stale;
  stale.slots.push_back(MakeFlushSlot(1, 30, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::TIMELINE_INVALIDATION}, stale);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  RendererFlushResult complete;
  complete.slots.push_back(MakeFlushSlot(1, 31, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::TIMELINE_INVALIDATION},
                                       complete);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}


TEST(TestRenderManagerRealization, ExactCurrentPreGpuFailureRetiresWithoutFreeingBackend)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 601);
  current.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  auto queued = CTestRenderManagerFlushAccess::MakeFrame(2, 602);
  queued.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);

  const auto result = RendererFrameRealizationResult::PreGpuFailure(
      current.handle, current.identity,
      RendererFrameRealizationFailureReason::IMPORT_FAILED);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, result));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(manager, current.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, current.handle.index),
            current.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::RetirementReason(manager, current.handle.index),
            CTestRenderManagerFlushAccess::FrameRealizationFailedRetirementReason());
  EXPECT_EQ(CTestRenderManagerFlushAccess::PresentStep(manager),
            CTestRenderManagerFlushAccess::PresentReadyStep());
}

TEST(TestRenderManagerRealization, ExactFailureWithoutQueuedSuccessorReturnsSchedulerIdle)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 611);
  current.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const auto result = RendererFrameRealizationResult::PreGpuFailure(
      current.handle, current.identity,
      RendererFrameRealizationFailureReason::UNSUPPORTED_SOURCE);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, result));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::PresentStep(manager),
            CTestRenderManagerFlushAccess::PresentIdleStep());
}

TEST(TestRenderManagerRealization, StaleGenerationCannotRetireReusedCurrentSlot)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 622);
  current.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  auto stale = CTestRenderManagerFlushAccess::MakeFrame(1, 621);
  const auto result = RendererFrameRealizationResult::PreGpuFailure(
      stale.handle, stale.identity,
      RendererFrameRealizationFailureReason::IMPORT_FAILED);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, result));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::RetirementReason(manager, current.handle.index),
            CTestRenderManagerFlushAccess::NoRetirementReason());
}

TEST(TestRenderManagerRealization, IdentityMismatchCannotRetireExactHandle)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 631);
  current.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  auto wrongIdentity = current.identity;
  ++wrongIdentity.sequence;
  const auto result = RendererFrameRealizationResult::PreGpuFailure(
      current.handle, wrongIdentity,
      RendererFrameRealizationFailureReason::IMPORTED_LAYOUT_INVALID);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, result));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
}

TEST(TestRenderManagerRealization, NoReportPreservesCurrentPresentation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 641);
  current.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  EXPECT_FALSE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, {}));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
}

TEST(TestRenderManagerRealization, ExactImportedRepresentationAttachesToCurrentOnly)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  KODI::VIDEO::RendererPresentationCapabilities capabilities;
  capabilities.rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  CTestRenderManagerFlushAccess::PublishRendererCapabilities(manager, capabilities);

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 701);
  current.sourceColorState.classification = KODI::VIDEO::VideoSourceClassification::SDR;
  current.sourceColorState.layout.kind = KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES;
  current.sourceColorState.layout.pixelFormat = AV_PIX_FMT_YUV420P;
  current.sourceColorState.layout.sampleDepth = 8;
  current.sourceColorState.layout.storageDepth = 8;
  current.sourceColorState.layout.planeCount = 3;
  ASSERT_TRUE(current.sourceColorState.IsStructurallyValid());
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  KODI::VIDEO::VideoImportedRepresentation representation;
  representation.kind = KODI::VIDEO::VideoImportedRepresentationKind::EXTERNAL_IMAGE;
  representation.sourceLayoutKind = KODI::VIDEO::VideoSourceLayoutKind::HARDWARE_PLANES;
  representation.decodedWidth = 1920;
  representation.decodedHeight = 1080;
  representation.sampleDepth = 10;
  representation.storageDepth = 16;
  representation.bitShift = 6;
  representation.planes.push_back({0, 1920, 1080, 1,
                                    {KODI::VIDEO::VideoImportedComponentMapping::COMPONENT_0,
                                     KODI::VIDEO::VideoImportedComponentMapping::NONE,
                                     KODI::VIDEO::VideoImportedComponentMapping::NONE,
                                     KODI::VIDEO::VideoImportedComponentMapping::NONE}});
  const KODI::VIDEO::VideoImportedRepresentationObservation observation{
      current.identity, current.handle,
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), representation};
  auto result = RendererFrameRealizationResult::ImportedRepresentationPublished(observation);
  result.processingTarget = KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  result.presentationDraw = RendererPresentationDrawObservation{
      current.identity, current.handle,
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager)};
  result.dolbyExecution = RendererDolbyExecutionObservation{
      true, true, false, false, true, true};

  // Synthetic transport test: the new bit must be copied only with the
  // accepted realization for this exact current presentation. This does not
  // qualify source-side RPU decoding or physical native presentation.
  ASSERT_TRUE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, result));
  const auto info = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(info.importedRepresentation.has_value());
  EXPECT_EQ(info.importedRepresentation->representation.kind,
            KODI::VIDEO::VideoImportedRepresentationKind::EXTERNAL_IMAGE);
  EXPECT_EQ(info.importedRepresentation->representation.planes[0].width, 1920U);
  ASSERT_TRUE(info.rendererExecution.has_value());
  EXPECT_EQ(info.rendererExecution->identity.epoch, current.identity.epoch);
  EXPECT_EQ(info.rendererExecution->identity.sequence, current.identity.sequence);
  EXPECT_EQ(info.rendererExecution->identity.timelineGeneration,
            current.identity.timelineGeneration);
  EXPECT_EQ(info.rendererExecution->handle, current.handle);
  EXPECT_EQ(info.rendererExecution->rendererExecutionGeneration,
            CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager));
  EXPECT_TRUE(info.rendererExecution->HasPresentationDraw());
  ASSERT_TRUE(info.rendererExecution->dolbyExecution.has_value());
  ASSERT_TRUE(info.rendererExecution->dolbyExecution->qualifiedRpuRenderInputAttached.has_value());
  EXPECT_TRUE(*info.rendererExecution->dolbyExecution->qualifiedRpuRenderInputAttached);
  const auto& runtimeRecords = CTestRenderManagerFlushAccess::RuntimeQualificationRecords(manager);
  ASSERT_EQ(runtimeRecords.size(), 1U);
  EXPECT_EQ(runtimeRecords.back().evidence.sessionId,
            "rm-" + std::to_string(CTestRenderManagerFlushAccess::RuntimeQualificationSessionId(manager)));
  EXPECT_EQ(runtimeRecords.back().presentation.identity.epoch, current.identity.epoch);
  EXPECT_EQ(runtimeRecords.back().presentation.identity.sequence, current.identity.sequence);
  EXPECT_EQ(runtimeRecords.back().presentation.identity.timelineGeneration,
            current.identity.timelineGeneration);
  EXPECT_EQ(runtimeRecords.back().presentation.handle, current.handle);
  EXPECT_EQ(runtimeRecords.back().presentation.importedRepresentation->representation.kind,
            KODI::VIDEO::VideoImportedRepresentationKind::EXTERNAL_IMAGE);
  EXPECT_EQ(runtimeRecords.back().evidence.renderQualified, true);
  EXPECT_EQ(runtimeRecords.back().evidence.runtimeQualified, false);
  EXPECT_EQ(runtimeRecords.back().evidence.outputCharacterized, false);
  EXPECT_EQ(runtimeRecords.back().evidence.processingTarget,
            "RGBA16_FLOAT_OR_BETTER");
  EXPECT_EQ(runtimeRecords.back().stage,
            KODI::VIDEO::VideoRuntimeQualificationStage::RENDER_QUALIFIED);
  EXPECT_NE(runtimeRecords.back().Serialize().find("processing=RGBA16_FLOAT_OR_BETTER"),
            std::string::npos);
  EXPECT_EQ(runtimeRecords.back().evidence.dolbyDescription, "ATTACHED");
  EXPECT_EQ(runtimeRecords.back().evidence.dolbyBaseResource, "ATTACHED");
  EXPECT_EQ(runtimeRecords.back().evidence.dolbyEnhancementResource, "ABSENT");
  EXPECT_NE(runtimeRecords.back().Serialize().find("dovi_description=ATTACHED"), std::string::npos);

  auto stale = observation;
  stale.identity.sequence++;
  auto staleIdentityResult = RendererFrameRealizationResult::ImportedRepresentationPublished(stale);
  staleIdentityResult.processingTarget =
      KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  staleIdentityResult.dolbyExecution = RendererDolbyExecutionObservation{
      true, true, false, false, true, false};
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HandleRealizationResult(manager, staleIdentityResult));
  const auto staleInfo = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(staleInfo.rendererExecution.has_value());
  EXPECT_EQ(staleInfo.rendererExecution->identity.epoch, current.identity.epoch);
  EXPECT_EQ(staleInfo.rendererExecution->identity.sequence, current.identity.sequence);
  EXPECT_EQ(staleInfo.rendererExecution->identity.timelineGeneration,
            current.identity.timelineGeneration);
  ASSERT_TRUE(staleInfo.rendererExecution->dolbyExecution.has_value());
  ASSERT_TRUE(staleInfo.rendererExecution->dolbyExecution->qualifiedRpuRenderInputAttached.has_value());
  EXPECT_TRUE(*staleInfo.rendererExecution->dolbyExecution->qualifiedRpuRenderInputAttached);
  stale = observation;
  stale.handle.generation++;
  auto staleHandleResult = RendererFrameRealizationResult::ImportedRepresentationPublished(stale);
  staleHandleResult.processingTarget =
      KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  staleHandleResult.dolbyExecution = RendererDolbyExecutionObservation{
      true, true, false, false, true, false};
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, staleHandleResult));
  stale = observation;
  stale.rendererExecutionGeneration++;
  auto staleResult = RendererFrameRealizationResult::ImportedRepresentationPublished(stale);
  staleResult.processingTarget = KODI::VIDEO::VideoRenderTargetFormat::RGBA16_FLOAT_OR_BETTER;
  staleResult.dolbyExecution = RendererDolbyExecutionObservation{
      true, true, false, false, true, false};
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, staleResult));
  const auto afterStale = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(afterStale.rendererExecution.has_value());
  ASSERT_TRUE(afterStale.rendererExecution->dolbyExecution.has_value());
  ASSERT_TRUE(afterStale.rendererExecution->dolbyExecution->qualifiedRpuRenderInputAttached.has_value());
  EXPECT_TRUE(*afterStale.rendererExecution->dolbyExecution->qualifiedRpuRenderInputAttached);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);

  CDVDClock failureClock;
  CRenderManager failureManager(failureClock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(failureManager, 3);
  const auto failedFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 702);
  CTestRenderManagerFlushAccess::SetCurrent(failureManager, failedFrame);
  const auto failure = RendererFrameRealizationResult::PreGpuFailure(
      failedFrame.handle, failedFrame.identity,
      RendererFrameRealizationFailureReason::IMPORT_FAILED);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::HandleRealizationResult(failureManager, failure));
  EXPECT_FALSE(failureManager.GetVideoPresentationInfo().importedRepresentation.has_value());
  const auto& failureRecords =
      CTestRenderManagerFlushAccess::RuntimeQualificationRecords(failureManager);
  ASSERT_EQ(failureRecords.size(), 1U);
  EXPECT_EQ(failureRecords.back().evidence.event, "render-failure");
  EXPECT_EQ(failureRecords.back().evidence.outcome,
            KODI::VIDEO::VideoRuntimeQualificationOutcome::FAIL);
  EXPECT_FALSE(failureRecords.back().presentation.importedRepresentation.has_value());
}

TEST(TestRenderManagerRealization, RuntimeQualificationSessionIsManagerLifetimeScoped)
{
  CDVDClock firstClock;
  CRenderManager first(firstClock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(first, 2);
  CTestRenderManagerFlushAccess::SetCurrent(
      first, CTestRenderManagerFlushAccess::MakeFrame(0, 801));

  KODI::VIDEO::VideoRuntimeQualificationEvidence evidence;
  evidence.event = "first";
  CTestRenderManagerFlushAccess::PublishRuntimeQualification(first, evidence);
  evidence.event = "second";
  CTestRenderManagerFlushAccess::PublishRuntimeQualification(first, evidence);
  const auto& firstRecords = CTestRenderManagerFlushAccess::RuntimeQualificationRecords(first);
  ASSERT_EQ(firstRecords.size(), 2U);
  EXPECT_EQ(firstRecords[0].evidence.sessionId,
            "rm-" + std::to_string(CTestRenderManagerFlushAccess::RuntimeQualificationSessionId(first)));
  EXPECT_EQ(firstRecords[0].evidence.sessionId, firstRecords[1].evidence.sessionId);

  CDVDClock secondClock;
  CRenderManager second(secondClock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(second, 2);
  CTestRenderManagerFlushAccess::SetCurrent(
      second, CTestRenderManagerFlushAccess::MakeFrame(0, 801));
  CTestRenderManagerFlushAccess::PublishRuntimeQualification(second, evidence);
  const auto& secondRecords = CTestRenderManagerFlushAccess::RuntimeQualificationRecords(second);
  ASSERT_EQ(secondRecords.size(), 1U);
  EXPECT_NE(firstRecords[0].evidence.sessionId, secondRecords[0].evidence.sessionId);
}

namespace
{
KODI::VIDEO::VideoImportedRepresentation MakeFs5TRepresentation(
    KODI::VIDEO::VideoImportedRepresentationKind kind, uint32_t marker)
{
  using namespace KODI::VIDEO;
  VideoImportedRepresentation representation;
  representation.kind = kind;
  representation.sourceLayoutKind =
      kind == VideoImportedRepresentationKind::SOFTWARE
          ? VideoSourceLayoutKind::SOFTWARE_PLANES
          : VideoSourceLayoutKind::HARDWARE_PLANES;
  representation.decodedWidth = marker;
  representation.decodedHeight = 720;
  representation.sampleDepth = kind == VideoImportedRepresentationKind::SOFTWARE ? 8 : 10;
  representation.storageDepth = kind == VideoImportedRepresentationKind::SOFTWARE ? 8 : 16;
  representation.bitShift = kind == VideoImportedRepresentationKind::SOFTWARE ? 0 : 6;
  representation.planes.push_back(
      {0, marker, 720, 1,
       {VideoImportedComponentMapping::COMPONENT_0, VideoImportedComponentMapping::NONE,
        VideoImportedComponentMapping::NONE, VideoImportedComponentMapping::NONE}});
  if (kind != VideoImportedRepresentationKind::EXTERNAL_IMAGE)
  {
    representation.planes.push_back(
        {1, marker / 2, 360, 1,
         {VideoImportedComponentMapping::COMPONENT_1, VideoImportedComponentMapping::NONE,
          VideoImportedComponentMapping::NONE, VideoImportedComponentMapping::NONE}});
  }
  return representation;
}

KODI::VIDEO::VideoImportedRepresentationObservation MakeFs5TObservation(
    const VideoPictureIdentity& identity,
    const RenderFrameHandle& handle,
    KODI::VIDEO::VideoImportedRepresentationKind kind,
    uint64_t rendererGeneration,
    uint32_t marker)
{
  return {identity, handle, rendererGeneration,
          MakeFs5TRepresentation(kind, marker)};
}

bool PublishFs5T(CRenderManager& manager,
                 const KODI::VIDEO::VideoImportedRepresentationObservation& observation)
{
  return CTestRenderManagerFlushAccess::HandleRealizationResult(
      manager, RendererFrameRealizationResult::ImportedRepresentationPublished(observation));
}
} // unnamed namespace

TEST(TestFS5T, ExactCurrentSuccessAndExactFactsArePublished)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 801);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  const auto observation = MakeFs5TObservation(
      current.identity, current.handle,
      KODI::VIDEO::VideoImportedRepresentationKind::SOFTWARE,
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 1280);

  ASSERT_TRUE(PublishFs5T(manager, observation));
  const auto info = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(info.importedRepresentation.has_value());
  EXPECT_EQ(info.importedRepresentation->identity.epoch, current.identity.epoch);
  EXPECT_EQ(info.importedRepresentation->identity.sequence, current.identity.sequence);
  EXPECT_EQ(info.importedRepresentation->identity.timelineGeneration,
            current.identity.timelineGeneration);
  EXPECT_EQ(info.importedRepresentation->handle, current.handle);
  EXPECT_EQ(info.importedRepresentation->representation.kind,
            KODI::VIDEO::VideoImportedRepresentationKind::SOFTWARE);
  EXPECT_EQ(info.importedRepresentation->representation.decodedWidth, 1280U);
  EXPECT_EQ(info.importedRepresentation->representation.planes.size(), 2U);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestFS5T, QueuedAndPastCannotContaminateCurrent)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 802);
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(2, 803);
  const auto past = CTestRenderManagerFlushAccess::MakeFrame(3, 804);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  const auto currentObservation = MakeFs5TObservation(
      current.identity, current.handle,
      KODI::VIDEO::VideoImportedRepresentationKind::VAAPI,
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 1920);
  ASSERT_TRUE(PublishFs5T(manager, currentObservation));
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  CTestRenderManagerFlushAccess::SetPast(manager, past);

  EXPECT_FALSE(PublishFs5T(
      manager, MakeFs5TObservation(
                   queued.identity, queued.handle,
                   KODI::VIDEO::VideoImportedRepresentationKind::EXTERNAL_IMAGE,
                   CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 640)));
  EXPECT_FALSE(PublishFs5T(
      manager, MakeFs5TObservation(
                   past.identity, past.handle,
                   KODI::VIDEO::VideoImportedRepresentationKind::EXTERNAL_IMAGE,
                   CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 800)));
  ASSERT_TRUE(manager.GetVideoPresentationInfo().importedRepresentation.has_value());
  EXPECT_EQ(manager.GetVideoPresentationInfo().importedRepresentation->representation.kind,
            KODI::VIDEO::VideoImportedRepresentationKind::VAAPI);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestFS5T, IdentityHandleAndExecutionGenerationStalenessIsRejected)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 805);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  const auto generation = CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  const auto valid = MakeFs5TObservation(
      current.identity, current.handle,
      KODI::VIDEO::VideoImportedRepresentationKind::VAAPI, generation, 1920);
  ASSERT_TRUE(PublishFs5T(manager, valid));

  auto stale = valid;
  ++stale.identity.sequence;
  EXPECT_FALSE(PublishFs5T(manager, stale));
  stale = valid;
  ++stale.handle.generation;
  EXPECT_FALSE(PublishFs5T(manager, stale));
  stale = valid;
  ++stale.rendererExecutionGeneration;
  EXPECT_FALSE(PublishFs5T(manager, stale));
  EXPECT_EQ(manager.GetVideoPresentationInfo().importedRepresentation->representation.decodedWidth,
            1920U);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestFS5T, ReusedSlotRetirementAndRendererReplacementRejectOldObservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer first(RendererSubmissionStatus::ACCEPTED,
                                RendererSubmissionCapacity::AVAILABLE);
  CTestSubmissionRenderer replacement(RendererSubmissionStatus::ACCEPTED,
                                      RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &first));
  const auto oldFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 806);
  CTestRenderManagerFlushAccess::SetCurrent(manager, oldFrame);
  const auto oldObservation = MakeFs5TObservation(
      oldFrame.identity, oldFrame.handle,
      KODI::VIDEO::VideoImportedRepresentationKind::VAAPI,
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 1920);
  ASSERT_TRUE(PublishFs5T(manager, oldObservation));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &replacement));
  const auto newFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 807);
  CTestRenderManagerFlushAccess::SetCurrent(manager, newFrame);
  EXPECT_FALSE(PublishFs5T(manager, oldObservation));
  EXPECT_FALSE(manager.GetVideoPresentationInfo().importedRepresentation.has_value());

  CTestRenderManagerFlushAccess::SetRetiring(manager, newFrame);
  EXPECT_FALSE(PublishFs5T(
      manager, MakeFs5TObservation(
                   newFrame.identity, newFrame.handle,
                   KODI::VIDEO::VideoImportedRepresentationKind::SOFTWARE,
                   CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 1280)));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestFS5T, TimelineInvalidationRejectsLateObservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 808);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  const auto observation = MakeFs5TObservation(
      frame.identity, frame.handle,
      KODI::VIDEO::VideoImportedRepresentationKind::EXTERNAL_IMAGE,
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 1920);
  ASSERT_TRUE(PublishFs5T(manager, observation));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, {});
  EXPECT_FALSE(PublishFs5T(manager, observation));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestFS5T, AbsentFailureAndInvalidEvidenceRemainUnknown)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 809);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  EXPECT_FALSE(manager.GetVideoPresentationInfo().importedRepresentation.has_value());
  const auto failure = RendererFrameRealizationResult::PreGpuFailure(
      frame.handle, frame.identity, RendererFrameRealizationFailureReason::IMPORT_FAILED);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, failure));
  EXPECT_FALSE(manager.GetVideoPresentationInfo().importedRepresentation.has_value());

  CDVDClock invalidClock;
  CRenderManager invalidManager(invalidClock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(invalidManager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(invalidManager, &renderer));
  const auto invalidFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 810);
  CTestRenderManagerFlushAccess::SetCurrent(invalidManager, invalidFrame);
  auto invalid = MakeFs5TObservation(
      invalidFrame.identity, invalidFrame.handle,
      KODI::VIDEO::VideoImportedRepresentationKind::SOFTWARE,
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(invalidManager), 1280);
  invalid.representation.planes.clear();
  EXPECT_FALSE(PublishFs5T(invalidManager, invalid));
  EXPECT_FALSE(invalidManager.GetVideoPresentationInfo().importedRepresentation.has_value());
  CTestRenderManagerFlushAccess::SetRenderer(invalidManager, nullptr);
}

TEST(TestFS5T, ReplacementRouteSucceedsAfterFailureAndContainsOldRoute)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const auto failed = CTestRenderManagerFlushAccess::MakeFrame(1, 811);
  CTestRenderManagerFlushAccess::SetCurrent(manager, failed);
  const auto failedObservation = MakeFs5TObservation(
      failed.identity, failed.handle,
      KODI::VIDEO::VideoImportedRepresentationKind::VAAPI,
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 1920);
  const auto failure = RendererFrameRealizationResult::PreGpuFailure(
      failed.handle, failed.identity, RendererFrameRealizationFailureReason::IMPORT_FAILED);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, failure));
  const auto replacement = CTestRenderManagerFlushAccess::MakeFrame(1, 812);
  CTestRenderManagerFlushAccess::SetCurrent(manager, replacement);
  EXPECT_FALSE(PublishFs5T(manager, failedObservation));
  ASSERT_TRUE(PublishFs5T(
      manager, MakeFs5TObservation(
                   replacement.identity, replacement.handle,
                   KODI::VIDEO::VideoImportedRepresentationKind::SOFTWARE,
                   CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager), 1280)));
  EXPECT_EQ(manager.GetVideoPresentationInfo().importedRepresentation->handle, replacement.handle);
  EXPECT_EQ(manager.GetVideoPresentationInfo().importedRepresentation->representation.kind,
            KODI::VIDEO::VideoImportedRepresentationKind::SOFTWARE);
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerRealization,
     QualifiedResourceRequirementVocabularyDoesNotInferOptional)
{
  KODI::VIDEO::QualifiedVideoResourceSet resources;

  EXPECT_TRUE(resources.IsStructurallyValid());

  EXPECT_EQ(
      resources.primary.requirement,
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED);

  EXPECT_EQ(
      resources.auxiliary.requirement,
      KODI::VIDEO::QualifiedVideoResourceRequirement::NONE);

  // OPTIONAL is a valid explicit vocabulary value. This test
  // does not claim that the current producer emits it.
  resources.auxiliary.requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement::OPTIONAL;

  EXPECT_TRUE(resources.IsStructurallyValid());

  // PRIMARY can never be optional or absent.
  resources.primary.requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement::NONE;

  EXPECT_FALSE(resources.IsStructurallyValid());
}

TEST(TestRenderManagerRealization, ExactRouteFailureIsPublishedAsReadOnlyPolicyEvidence)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current =
      CTestRenderManagerFlushAccess::MakeFrame(1, 646);
  current.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;

  // Concrete non-default source truth: this must not pass by
  // comparing UNKNOWN with UNKNOWN.
  current.qualifiedResources.primary = {
      KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE,
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED};
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const auto result =
      RendererFrameRealizationResult::PreGpuFailure(
          current.handle,
          current.identity,
          RendererFrameRealizationFailureReason::IMPORT_FAILED,
          RendererRouteFailureReason::INTEROPERABILITY_UNAVAILABLE,
          RendererRealizationRouteKind::EXTERNAL_RESOURCE,
          RendererRealizationResourceRole::PRIMARY);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::HandleRealizationResult(
          manager, result));

  const auto first =
      manager.GetFrameRealizationFailureObservation(
          current.identity.timelineGeneration);

  ASSERT_TRUE(first.has_value());

  EXPECT_EQ(
      first->sourceLayoutKind,
      KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE);

  EXPECT_EQ(
      first->resourceRequirement,
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED);

  EXPECT_EQ(
      first->realizationReason,
      RendererFrameRealizationFailureReason::IMPORT_FAILED);
  EXPECT_EQ(
      first->routeFailure,
      RendererRouteFailureReason::INTEROPERABILITY_UNAVAILABLE);
  EXPECT_EQ(
      first->routeKind,
      RendererRealizationRouteKind::EXTERNAL_RESOURCE);
  EXPECT_EQ(
      first->resourceRole,
      RendererRealizationResourceRole::PRIMARY);
  EXPECT_GT(first->serial, 0U);
  EXPECT_EQ(first->handle, current.handle);
  EXPECT_EQ(first->identity.epoch, current.identity.epoch);
  EXPECT_EQ(first->identity.sequence, current.identity.sequence);
  EXPECT_EQ(
      first->identity.timelineGeneration,
      current.identity.timelineGeneration);

  // Observation is read-only. Reading it cannot consume or alter it.
  const auto second =
      manager.GetFrameRealizationFailureObservation(
          current.identity.timelineGeneration);

  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->serial, first->serial);
  EXPECT_EQ(second->handle, first->handle);
  EXPECT_EQ(second->routeFailure, first->routeFailure);

  // Serial filtering is also read-only: already-observed evidence is hidden
  // from that consumer without being destroyed globally.
  EXPECT_FALSE(
      manager.GetFrameRealizationFailureObservation(
          current.identity.timelineGeneration,
          first->serial)
          .has_value());
}

TEST(TestRenderManagerRealization, TimelineFilterDoesNotDestroyExactFailureEvidence)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current =
      CTestRenderManagerFlushAccess::MakeFrame(1, 647);
  current.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const auto result =
      RendererFrameRealizationResult::PreGpuFailure(
          current.handle,
          current.identity,
          RendererFrameRealizationFailureReason::IMPORT_FAILED,
          RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED,
          RendererRealizationRouteKind::HOST_PLANES,
          RendererRealizationResourceRole::PRIMARY);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::HandleRealizationResult(
          manager, result));

  EXPECT_FALSE(
      manager.GetFrameRealizationFailureObservation(
          current.identity.timelineGeneration + 1)
          .has_value());

  // A mismatched timeline query is observation-only. Exact evidence remains
  // available to the matching timeline.
  const auto exact =
      manager.GetFrameRealizationFailureObservation(
          current.identity.timelineGeneration);

  ASSERT_TRUE(exact.has_value());
  EXPECT_EQ(
      exact->routeFailure,
      RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED);
  EXPECT_EQ(
      exact->routeKind,
      RendererRealizationRouteKind::HOST_PLANES);
  EXPECT_EQ(
      exact->resourceRole,
      RendererRealizationResourceRole::PRIMARY);
  EXPECT_EQ(exact->handle, current.handle);
}

TEST(TestRenderManagerRealization, AuxiliaryFailurePreservesGenericRouteEvidence)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current =
      CTestRenderManagerFlushAccess::MakeFrame(1, 648);
  current.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;

  // Deliberately make PRIMARY and AUXILIARY different.
  current.qualifiedResources.primary = {
      KODI::VIDEO::VideoSourceLayoutKind::PLATFORM_OPAQUE,
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED};

  current.qualifiedResources.auxiliary = {
      KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES,
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED};
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const auto result =
      RendererFrameRealizationResult::PreGpuFailure(
          current.handle,
          current.identity,
          RendererFrameRealizationFailureReason::IMPORT_FAILED,
          RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED,
          RendererRealizationRouteKind::HOST_PLANES,
          RendererRealizationResourceRole::AUXILIARY);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::HandleRealizationResult(
          manager, result));

  const auto observation =
      manager.GetFrameRealizationFailureObservation(
          current.identity.timelineGeneration);

  ASSERT_TRUE(observation.has_value());

  EXPECT_EQ(
      observation->sourceLayoutKind,
      KODI::VIDEO::VideoSourceLayoutKind::SOFTWARE_PLANES);

  EXPECT_EQ(
      observation->resourceRequirement,
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED);

  EXPECT_NE(
      observation->sourceLayoutKind,
      current.qualifiedResources.primary.sourceLayoutKind);
  EXPECT_EQ(
      observation->routeKind,
      RendererRealizationRouteKind::HOST_PLANES);
  EXPECT_EQ(
      observation->resourceRole,
      RendererRealizationResourceRole::AUXILIARY);
  EXPECT_EQ(
      observation->routeFailure,
      RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED);
}

TEST(TestRenderManagerRealization, DiagnosticSuppressionPublishesNoRouteFailure)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current =
      CTestRenderManagerFlushAccess::MakeFrame(1, 648);
  current.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const auto result =
      RendererFrameRealizationResult::PreGpuFailure(
          current.handle,
          current.identity,
          RendererFrameRealizationFailureReason::
              DIAGNOSTIC_RENDER_SUPPRESSED);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::HandleRealizationResult(
          manager, result));

  EXPECT_FALSE(
      manager.GetFrameRealizationFailureObservation(
          current.identity.timelineGeneration)
          .has_value());
}

TEST(TestRenderManagerRealization, DuplicateFailureCannotRetireOrNotifyTwice)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 651);
  current.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const auto result = RendererFrameRealizationResult::PreGpuFailure(
      current.handle, current.identity,
      RendererFrameRealizationFailureReason::IMPORT_PUBLICATION_FAILED);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, result));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(manager, current.handle));

  EXPECT_FALSE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, result));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(manager, current.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::RetirementReason(manager, current.handle.index),
            CTestRenderManagerFlushAccess::FrameRealizationFailedRetirementReason());
}

TEST(TestRenderManagerRealization, AllProducerReasonsUseSameOwnershipRetirement)
{
  const std::array<RendererFrameRealizationFailureReason, 5> reasons{
      RendererFrameRealizationFailureReason::UNSUPPORTED_SOURCE,
      RendererFrameRealizationFailureReason::IMPORT_FAILED,
      RendererFrameRealizationFailureReason::IMPORTED_LAYOUT_INVALID,
      RendererFrameRealizationFailureReason::IMPORT_PUBLICATION_FAILED,
      RendererFrameRealizationFailureReason::DIAGNOSTIC_RENDER_SUPPRESSED};

  uint64_t generation = 661;
  for (const auto reason : reasons)
  {
    CDVDClock clock;
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

    auto current = CTestRenderManagerFlushAccess::MakeFrame(1, generation++);
    current.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
    CTestRenderManagerFlushAccess::SetCurrent(manager, current);

    const auto result =
        RendererFrameRealizationResult::PreGpuFailure(current.handle, current.identity, reason);

    EXPECT_TRUE(CTestRenderManagerFlushAccess::HandleRealizationResult(manager, result));
    EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
    EXPECT_EQ(CTestRenderManagerFlushAccess::RetirementReason(manager, current.handle.index),
              CTestRenderManagerFlushAccess::FrameRealizationFailedRetirementReason());
    EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, current.handle.index),
              current.handle);
  }
}

TEST(TestRenderManagerShutdown, BoundedPollingCompletesBeforeRendererDeletion)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  auto* renderer = new CTestSubmissionRenderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  // ReconcileRendererShutdown now performs the normal generation-qualified
  // TryReleaseBuffer handshake after each non-terminal flush. Keep this
  // legacy test focused on bounded flush polling by holding physical release
  // pending until its existing third-flush RELEASED disposition arrives.
  renderer->releaseStatuses = {
      RendererReleaseStatus::PENDING,
      RendererReleaseStatus::PENDING};
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, renderer));
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 101);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  size_t attempts = 0;
  size_t waits = 0;
  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 3,
      [&]()
      {
        RendererFlushResult result;
        result.slots.push_back(MakeFlushSlot(1, 101, false, false, false, (++attempts == 3 ? RendererReleaseStatus::RELEASED : RendererReleaseStatus::PENDING)));
        return result;
      },
      [&]()
      {
        ++waits;
        return true;
      });

  EXPECT_TRUE(complete);
  EXPECT_EQ(attempts, 3);
  EXPECT_EQ(waits, 2);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::DeleteRenderer(manager));
}

TEST(TestRenderManagerShutdown,
     ShutdownRetriesGenerationQualifiedTerminalRelease)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);

  renderer.releaseStatuses = {
      RendererReleaseStatus::PENDING,
      RendererReleaseStatus::RELEASED};

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 105, 0.0, FS_NONE,
      CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::BACKEND_RETAINED);

  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  size_t flushAttempts = 0;
  size_t waits = 0;

  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 3,
      [&]()
      {
        ++flushAttempts;
        return RendererFlushResult{};
      },
      [&]()
      {
        ++waits;
        return true;
      });

  EXPECT_TRUE(complete);
  EXPECT_EQ(flushAttempts, 2U);
  EXPECT_EQ(waits, 1U);

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);
  EXPECT_EQ(renderer.retirementNotifications[0].reason,
            RendererRetirementReason::SHUTDOWN);

  ASSERT_EQ(renderer.releasedHandles.size(), 2U);
  EXPECT_EQ(renderer.releasedHandles[0], frame.handle);
  EXPECT_EQ(renderer.releasedHandles[1], frame.handle);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(
          manager, frame.handle.index));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(
          manager));

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerShutdown,
     PreexistingRetirementNotificationIsDrainedBeforeFirstFlush)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 106);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::PRESENTATION_RESET));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, frame.handle));

  bool notificationObservedBeforeFlush = false;
  RendererFlushResult terminal;
  terminal.slots.push_back(
      MakeFlushSlot(frame.handle.index, frame.handle.generation, false, false,
                    false, RendererReleaseStatus::RELEASED));

  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1,
      [&]()
      {
        notificationObservedBeforeFlush =
            renderer.retirementNotifications.size() == 1U;
        return terminal;
      },
      []() { return true; });

  EXPECT_TRUE(notificationObservedBeforeFlush);
  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);
  EXPECT_EQ(renderer.retirementNotifications[0].reason,
            RendererRetirementReason::PRESENTATION_RESET);
  EXPECT_TRUE(complete);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(
      manager, frame.handle.index));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerShutdown, TimeoutLeavesRetiringGenerationExplicit)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 111);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  size_t attempts = 0;
  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 2,
      [&]()
      {
        ++attempts;
        RendererFlushResult result;
        result.slots.push_back(MakeFlushSlot(1, 111, false, false, false, RendererReleaseStatus::PENDING));
        return result;
      },
      []() { return true; });

  EXPECT_FALSE(complete);
  EXPECT_EQ(attempts, 2);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::DeleteRenderer(manager));
}

TEST(TestRenderManagerShutdown, WaitInterruptionLeavesOwnershipExplicit)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 121);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  size_t attempts = 0;
  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 5,
      [&]()
      {
        ++attempts;
        RendererFlushResult result;
        result.slots.push_back(MakeFlushSlot(1, 121, false, false, false, RendererReleaseStatus::PENDING));
        return result;
      },
      []() { return false; });

  EXPECT_FALSE(complete);
  EXPECT_EQ(attempts, 1);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerShutdown, SubmissionIsRetiredAfterAdmissionCloses)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 131);
  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);

  RendererFlushResult result;
  result.slots.push_back(MakeFlushSlot(1, 131, false, false, false, RendererReleaseStatus::RELEASED));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1, [result]() { return result; }, []() { return true; }));

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
  EXPECT_FALSE(manager.ReservePresentation({1, 132, 1}).has_value());

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);
  EXPECT_EQ(renderer.retirementNotifications[0].reason,
            RendererRetirementReason::SHUTDOWN);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerShutdown, StaleCompletionCannotFinishNewerGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 141);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult stale;
  stale.slots.push_back(MakeFlushSlot(1, 140, false, false, false, RendererReleaseStatus::RELEASED));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1, [stale]() { return stale; }, []() { return true; }));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));

  RendererFlushResult exact;
  exact.slots.push_back(MakeFlushSlot(1, 141, false, false, false, RendererReleaseStatus::RELEASED));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1, [exact]() { return exact; }, []() { return true; }));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, 1));
}

TEST(TestRenderManagerShutdown, RepeatedCompletedShutdownIsSafe)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  RendererFlushResult terminal;
  terminal.gpuIdle = true;

  const auto reconcile = [&]()
  {
    return CTestRenderManagerFlushAccess::ReconcileShutdown(
        manager, 1, [terminal]() { return terminal; }, []() { return true; });
  };

  EXPECT_TRUE(reconcile());
  EXPECT_TRUE(reconcile());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
}

TEST(TestRenderManagerShutdown, BackendPollingAllowsCompletionThreadToAcquirePresentationLock)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 151);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  std::promise<void> lockAcquired;
  std::future<void> acquired = lockAcquired.get_future();
  std::thread completionThread;
  bool progressedWhileFlushWasRunning = false;

  const bool complete = CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1,
      [&]()
      {
        completionThread = std::thread(
            [&]()
            {
              manager.ClosePresentationAdmission();
              lockAcquired.set_value();
            });
        progressedWhileFlushWasRunning =
            acquired.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
        RendererFlushResult result;
        result.slots.push_back(MakeFlushSlot(1, 151, false, false, false, RendererReleaseStatus::RELEASED));
        return result;
      },
      []() { return true; });

  completionThread.join();
  EXPECT_TRUE(progressedWhileFlushWasRunning);
  EXPECT_TRUE(complete);
}

TEST(TestRenderManagerShutdown, TimeoutBlocksSubsequentPlaybackStart)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetTerminalShutdownPending(manager, true);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 161);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  RendererFlushResult pending;
  pending.slots.push_back(MakeFlushSlot(1, 161, false, false, false, RendererReleaseStatus::PENDING));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ReconcileShutdown(
      manager, 1, [pending]() { return pending; }, []() { return true; }));

  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsPlaybackStartAllowed(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerShutdown, TerminalOwnershipClassificationIsTypedAndFailClosed)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = true;

  const auto quiescent =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  const int quiescentDisposition =
      CTestRenderManagerFlushAccess::ClassifyTerminalOwnership(true, quiescent);
  EXPECT_EQ(quiescentDisposition,
            CTestRenderManagerFlushAccess::QuiescentTerminalOwnership());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(
      quiescentDisposition));

  renderer.completion.present = true;
  renderer.completion.contained = 1;
  const auto rendererOnly =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  const int rendererOnlyDisposition =
      CTestRenderManagerFlushAccess::ClassifyTerminalOwnership(true, rendererOnly);
  EXPECT_EQ(rendererOnlyDisposition,
            CTestRenderManagerFlushAccess::ProcessFatalTerminalOwnership());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(
      rendererOnlyDisposition));
}

TEST(TestRenderManagerShutdown, ExactContainedLifetimeIsClassifiedButStillFailFast)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto retained = CTestRenderManagerFlushAccess::MakeFrame(1, 471);
  retained.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = true;
  renderer.completion.present = true;
  renderer.completion.contained = 1;
  renderer.slots.emplace_back();
  auto& rendererSlot = renderer.slots.back();
  rendererSlot.slotIndex = retained.handle.index;
  rendererSlot.slotGeneration = retained.handle.generation;
  rendererSlot.presentationIdentity = retained.identity;
  rendererSlot.primaryHandle = retained.handle;

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  const int disposition =
      CTestRenderManagerFlushAccess::ClassifyTerminalOwnership(true, census);

  EXPECT_EQ(disposition,
            CTestRenderManagerFlushAccess::ContainedTerminalOwnership());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(
      disposition));
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::BackendHandle(manager, retained.handle.index),
      retained.handle);
}


TEST(TestRenderManagerShutdown, ContainedUnresolvedTransferredAllowsRendererDeletion)
{
  const int contained = CTestRenderManagerFlushAccess::ContainedTerminalOwnership();
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalOwnershipTransfer(contained));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus::TRANSFERRED));
}

TEST(TestRenderManagerShutdown, ContainedUnresolvedAlreadyTransferredAllowsRendererDeletion)
{
  const int contained = CTestRenderManagerFlushAccess::ContainedTerminalOwnership();
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalOwnershipTransfer(contained));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus::ALREADY_TRANSFERRED));
}

TEST(TestRenderManagerShutdown, ContainedUnresolvedNotRequiredRemainsFatal)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus::NOT_REQUIRED));
}

TEST(TestRenderManagerShutdown, ContainedUnresolvedUnsupportedRemainsFatal)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus::UNSUPPORTED));
}

TEST(TestRenderManagerShutdown, ContainedUnresolvedStaleContextRemainsFatal)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus::STALE_CONTEXT));
}

TEST(TestRenderManagerShutdown, ContainedUnresolvedContextUnavailableRemainsFatal)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus::CONTEXT_UNAVAILABLE));
}

TEST(TestRenderManagerShutdown, ContainedUnresolvedRetentionRejectedRemainsFatal)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus::RETENTION_REJECTED));
}

TEST(TestRenderManagerShutdown, ContainedUnresolvedBackendErrorRemainsFatal)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(
      RendererTerminalPhysicalOwnershipTransferStatus::BACKEND_ERROR));
}

TEST(TestRenderManagerShutdown, ProcessFatalNeverUsesTerminalTransferAsEscape)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::RequiresTerminalOwnershipTransfer(
      CTestRenderManagerFlushAccess::ProcessFatalTerminalOwnership()));
}

TEST(TestRenderManagerShutdown, QuiescentDestructorDoesNotRequireTerminalTransfer)
{
  EXPECT_FALSE(CTestRenderManagerFlushAccess::RequiresTerminalOwnershipTransfer(
      CTestRenderManagerFlushAccess::QuiescentTerminalOwnership()));
}

TEST(TestRenderManagerShutdown, WrongLifecycleThreadRemainsFatalBeforeContainedTransfer)
{
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.terminalTransferStatus =
      RendererTerminalPhysicalOwnershipTransferStatus::TRANSFERRED;

  EXPECT_FALSE(CTestRenderManagerFlushAccess::RendererLifecycleMutationAllowed(false));
  EXPECT_EQ(renderer.terminalTransferCalls, 0U);
}

TEST(TestRenderManagerShutdown, TransferIsCalledExactlyOnceForContainedUnresolved)
{
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.terminalTransferStatus =
      RendererTerminalPhysicalOwnershipTransferStatus::TRANSFERRED;

  const int contained = CTestRenderManagerFlushAccess::ContainedTerminalOwnership();
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalOwnershipTransfer(contained));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RendererLifecycleMutationAllowed(true));

  const auto status = renderer.TransferTerminalPhysicalOwnership();
  EXPECT_TRUE(CTestRenderManagerFlushAccess::TerminalOwnershipTransferAcknowledged(status));
  EXPECT_EQ(renderer.terminalTransferCalls, 1U);
}

TEST(TestRenderManagerShutdown, P1_1AContainedClassificationRemainsUnchanged)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto retained = CTestRenderManagerFlushAccess::MakeFrame(1, 491);
  retained.submissionDisposition = RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = true;
  renderer.completion.present = true;
  renderer.completion.contained = 1;
  renderer.slots.emplace_back();
  auto& rendererSlot = renderer.slots.back();
  rendererSlot.slotIndex = retained.handle.index;
  rendererSlot.slotGeneration = retained.handle.generation;
  rendererSlot.presentationIdentity = retained.identity;
  rendererSlot.primaryHandle = retained.handle;

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  const int disposition =
      CTestRenderManagerFlushAccess::ClassifyTerminalOwnership(true, census);

  EXPECT_EQ(disposition, CTestRenderManagerFlushAccess::ContainedTerminalOwnership());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(disposition));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalOwnershipTransfer(disposition));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, retained.handle.index),
            retained.handle);
}

TEST(TestRenderManagerShutdown, ContainmentRejectsRendererGenerationMismatch)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto retained = CTestRenderManagerFlushAccess::MakeFrame(1, 472);
  retained.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = true;
  renderer.completion.present = true;
  renderer.completion.contained = 1;
  renderer.slots.emplace_back();
  auto& rendererSlot = renderer.slots.back();
  rendererSlot.slotIndex = retained.handle.index;
  rendererSlot.slotGeneration = retained.handle.generation + 1;
  rendererSlot.presentationIdentity = retained.identity;
  rendererSlot.primaryHandle =
      RenderFrameHandle{retained.handle.index, retained.handle.generation + 1};

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  const int disposition =
      CTestRenderManagerFlushAccess::ClassifyTerminalOwnership(true, census);

  EXPECT_EQ(disposition,
            CTestRenderManagerFlushAccess::ProcessFatalTerminalOwnership());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(
      disposition));
}

TEST(TestRenderManagerShutdown, UnsupportedRendererCensusCannotDowngradeManagerOwnership)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto retained = CTestRenderManagerFlushAccess::MakeFrame(1, 473);
  retained.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  RendererPhysicalOwnershipCensus renderer;
  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  const int disposition =
      CTestRenderManagerFlushAccess::ClassifyTerminalOwnership(true, census);

  EXPECT_EQ(disposition,
            CTestRenderManagerFlushAccess::ProcessFatalTerminalOwnership());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(
      disposition));
}

TEST(TestRenderManagerShutdown, OwnershipBeyondConfiguredQueueBlocksTerminalDestruction)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto retained = CTestRenderManagerFlushAccess::MakeFrame(5, 171);
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  const bool unresolved = CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager);
  EXPECT_TRUE(unresolved);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::DeleteRenderer(manager));
  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = true;
  renderer.completion.present = true;
  renderer.completion.contained = 1;
  renderer.slots.emplace_back();
  renderer.slots.back().slotIndex = retained.handle.index;
  renderer.slots.back().slotGeneration = retained.handle.generation;
  renderer.slots.back().presentationIdentity = retained.identity;
  renderer.slots.back().primaryHandle = retained.handle;

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  const int disposition =
      CTestRenderManagerFlushAccess::ClassifyTerminalOwnership(true, census);
  EXPECT_EQ(disposition,
            CTestRenderManagerFlushAccess::ProcessFatalTerminalOwnership());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RequiresTerminalDestructorFailure(
      disposition));
}

TEST(TestRenderManagerShutdown, PhysicalOwnershipCensusIncludesOrphanBackendHandleWithoutPresentation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const RenderFrameHandle orphan{1, 401};
  CTestRenderManagerFlushAccess::SetBackendHandle(manager, orphan.index, orphan);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager);
  ASSERT_TRUE(census.managerUnresolved);
  ASSERT_EQ(census.managerUnresolvedCount, 1U);
  ASSERT_EQ(census.managerSlots.size(), 1U);

  const auto& slot = census.managerSlots.front();
  EXPECT_EQ(slot.index, 1U);
  EXPECT_TRUE(slot.insideConfiguredQueue);
  EXPECT_FALSE(slot.presentation.has_value());
  EXPECT_EQ(slot.backendHandle, orphan);
  EXPECT_FALSE(slot.backendMatchesPresentation);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, orphan.index),
            orphan);
}

TEST(TestRenderManagerShutdown, ShutdownPhysicalScanClassifiesOwnershipBeyondConfiguredQueue)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto retained = CTestRenderManagerFlushAccess::MakeFrame(5, 371);
  retained.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  const auto scan =
      CTestRenderManagerFlushAccess::ShutdownPhysicalOwnershipScan(manager);

  EXPECT_EQ(scan.unresolvedCount, 1U);
  EXPECT_EQ(scan.outOfConfiguredPoolCount, 1U);
  EXPECT_EQ(scan.actionableCount, 0U);
  EXPECT_TRUE(scan.backendReleaseCandidates.empty());

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::BackendHandle(manager, retained.handle.index),
      retained.handle);
}

TEST(TestRenderManagerShutdown, ShutdownPhysicalScanClassifiesOrphanBackendHandle)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const RenderFrameHandle orphan{1, 372};
  CTestRenderManagerFlushAccess::SetBackendHandle(
      manager, orphan.index, orphan);

  const auto scan =
      CTestRenderManagerFlushAccess::ShutdownPhysicalOwnershipScan(manager);

  EXPECT_EQ(scan.unresolvedCount, 1U);
  EXPECT_EQ(scan.orphanBackendHandleCount, 1U);
  EXPECT_EQ(scan.actionableCount, 0U);
  EXPECT_TRUE(scan.backendReleaseCandidates.empty());
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::BackendHandle(manager, orphan.index),
      orphan);
}

TEST(TestRenderManagerShutdown, ShutdownPhysicalScanSelectsExactCurrentPoolRetiringGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto retained = CTestRenderManagerFlushAccess::MakeFrame(1, 373);
  retained.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  const auto scan =
      CTestRenderManagerFlushAccess::ShutdownPhysicalOwnershipScan(manager);

  EXPECT_EQ(scan.unresolvedCount, 1U);
  EXPECT_EQ(scan.actionableCount, 1U);
  EXPECT_EQ(scan.outOfConfiguredPoolCount, 0U);
  EXPECT_EQ(scan.orphanBackendHandleCount, 0U);
  EXPECT_EQ(scan.invalidRetiringRecordCount, 0U);
  ASSERT_EQ(scan.backendReleaseCandidates.size(), 1U);
  EXPECT_EQ(scan.backendReleaseCandidates.front().handle, retained.handle);
}

TEST(TestRenderManagerShutdown, ShutdownPhysicalScanDefersCallerRetainedWithoutBackendHandle)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto retained = CTestRenderManagerFlushAccess::MakeFrame(1, 3731);
  retained.submissionDisposition =
      RendererSubmissionDisposition::CALLER_RETAINED;
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  // SetRetiring creates a generic exact backend handle for test convenience.
  // Caller-retained ownership must carry no backend generation.
  CTestRenderManagerFlushAccess::SetBackendHandle(manager, retained.handle.index, {});

  const auto scan =
      CTestRenderManagerFlushAccess::ShutdownPhysicalOwnershipScan(manager);

  EXPECT_EQ(scan.unresolvedCount, 1U);
  EXPECT_EQ(scan.deferredCount, 1U);
  EXPECT_EQ(scan.invalidRetiringRecordCount, 0U);
  EXPECT_EQ(scan.orphanBackendHandleCount, 0U);
  EXPECT_EQ(scan.actionableCount, 0U);
  EXPECT_TRUE(scan.backendReleaseCandidates.empty());
}

TEST(TestRenderManagerShutdown, ShutdownPhysicalScanRejectsStaleBackendGeneration)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  auto retained = CTestRenderManagerFlushAccess::MakeFrame(1, 374);
  retained.submissionDisposition =
      RendererSubmissionDisposition::BACKEND_RETAINED;
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  const RenderFrameHandle newer{1, 375};
  CTestRenderManagerFlushAccess::SetBackendHandle(manager, 1, newer);

  const auto scan =
      CTestRenderManagerFlushAccess::ShutdownPhysicalOwnershipScan(manager);

  EXPECT_EQ(scan.unresolvedCount, 1U);
  EXPECT_EQ(scan.invalidRetiringRecordCount, 1U);
  EXPECT_EQ(scan.actionableCount, 0U);
  EXPECT_TRUE(scan.backendReleaseCandidates.empty());
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, 1), newer);
}

TEST(TestRenderManagerShutdown, PhysicalOwnershipCensusIncludesSlotBeyondConfiguredQueue)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  const auto retained = CTestRenderManagerFlushAccess::MakeFrame(5, 411);
  CTestRenderManagerFlushAccess::SetRetiring(manager, retained);

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager);
  ASSERT_TRUE(census.managerUnresolved);
  ASSERT_EQ(census.managerSlots.size(), 1U);

  const auto& slot = census.managerSlots.front();
  EXPECT_EQ(slot.index, 5U);
  EXPECT_FALSE(slot.insideConfiguredQueue);
  ASSERT_TRUE(slot.presentation.has_value());
  EXPECT_EQ(slot.presentation->handle, retained.handle);
  EXPECT_EQ(slot.backendHandle, retained.handle);
  EXPECT_TRUE(slot.backendMatchesPresentation);
}

TEST(TestRenderManagerShutdown, PhysicalOwnershipCensusCarriesRendererLocalOrphanWithoutRmMutation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = true;
  renderer.rendererExecutionGeneration = 73;
  renderer.slots.emplace_back();
  renderer.slots.back().slotIndex = 2;
  renderer.slots.back().slotGeneration = 19;
  renderer.slots.back().state = 1;

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  EXPECT_FALSE(census.managerUnresolved);
  EXPECT_TRUE(census.rendererUnresolved);
  ASSERT_EQ(census.renderer.slots.size(), 1U);
  EXPECT_EQ(census.renderer.rendererExecutionGeneration, 73U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasUnresolvedPhysicalOwnership(manager));
}

TEST(TestRenderManagerShutdown, PhysicalOwnershipCensusIncludesCompletionProviderOwnership)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = true;
  renderer.completion.present = true;
  renderer.completion.capacity = 8;
  renderer.completion.activeReservations = 2;
  renderer.completion.attachedPending = 1;
  renderer.completion.contained = 1;

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  EXPECT_FALSE(census.managerUnresolved);
  EXPECT_TRUE(census.rendererUnresolved);
  EXPECT_EQ(census.renderer.completion.capacity, 8U);
  EXPECT_EQ(census.renderer.completion.activeReservations, 2U);
  EXPECT_EQ(census.renderer.completion.attachedPending, 1U);
  EXPECT_EQ(census.renderer.completion.contained, 1U);
}

TEST(TestRenderManagerShutdown, PhysicalOwnershipCensusIncludesRenderTargetOwnership)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = true;
  renderer.target.present = true;
  renderer.target.lifecycle = 2;
  renderer.target.borrowCount = 1;
  renderer.target.outstandingUseCount = 2;
  renderer.target.pendingPresenterUseCount = 1;
  renderer.target.renderUseRecordCount = 2;
  renderer.target.hasCurrentContent = true;
  renderer.target.currentContentLifecycle = 4;
  renderer.target.currentContentPhysicalCompletion = 1;

  const auto census =
      CTestRenderManagerFlushAccess::PhysicalOwnershipCensus(manager, renderer);
  EXPECT_FALSE(census.managerUnresolved);
  EXPECT_TRUE(census.rendererUnresolved);
  EXPECT_EQ(census.renderer.target.borrowCount, 1U);
  EXPECT_EQ(census.renderer.target.outstandingUseCount, 2U);
  EXPECT_TRUE(census.renderer.target.hasCurrentContent);
}

TEST(TestRenderManagerShutdown, UnavailableRendererCensusIsNotReportedQuiescent)
{
  RendererPhysicalOwnershipCensus renderer;
  renderer.supported = true;
  renderer.available = false;

  EXPECT_FALSE(renderer.HasUnresolved());
  EXPECT_FALSE(renderer.IsQuiescent());
}

TEST(TestRenderManagerFrameAdvance, NormalPausedRepeatIsSatisfiedByCurrentTimeline)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 41);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const VideoPictureIdentity next{1, 42, 1};
  EXPECT_TRUE(CTestRenderManagerFlushAccess::PausedPresentationSatisfied(
      manager, next, CRenderManager::PresentationRequestType::NORMAL));
}

TEST(TestRenderManagerFrameAdvance, NewSequenceIsNotSuppressedAsPausedRepeat)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 51);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const VideoPictureIdentity next{1, 52, 1};
  EXPECT_FALSE(CTestRenderManagerFlushAccess::PausedPresentationSatisfied(
      manager, next, CRenderManager::PresentationRequestType::FRAME_ADVANCE));
}

TEST(TestRenderManagerFrameAdvance, RetryOfSameAdvanceSequenceIsSuppressed)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 61);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::PausedPresentationSatisfied(
      manager, current.identity, CRenderManager::PresentationRequestType::FRAME_ADVANCE));
}

TEST(TestRenderManagerFrameAdvance, PausedSatisfiedWaitIsBoundedWithoutReserving)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 71);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  volatile std::atomic_bool stop{false};

  const auto outcome = manager.WaitForBuffer(
      stop, 0ms, {}, VideoPictureIdentity{1, 72, 1},
      CRenderManager::PresentationRequestType::NORMAL);

  EXPECT_EQ(outcome.result, CRenderManager::BufferWaitResult::ALREADY_SATISFIED);
  EXPECT_FALSE(outcome.reservation.IsValid());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
}

TEST(TestRenderManagerFrameAdvance, PausedSatisfiedWaitHonorsPriorityInterrupt)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 81);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  volatile std::atomic_bool stop{false};

  const auto outcome = manager.WaitForBuffer(
      stop, 500ms, [] { return true; }, VideoPictureIdentity{1, 82, 1},
      CRenderManager::PresentationRequestType::NORMAL);

  EXPECT_EQ(outcome.result, CRenderManager::BufferWaitResult::INTERRUPTED);
  EXPECT_FALSE(outcome.reservation.IsValid());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
}

TEST(TestRenderManagerFrameAdvance, PausedSatisfiedWaitHonorsStop)
{
  CDVDClock clock;
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 91);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  volatile std::atomic_bool stop{true};

  const auto outcome = manager.WaitForBuffer(
      stop, 500ms, {}, VideoPictureIdentity{1, 92, 1},
      CRenderManager::PresentationRequestType::NORMAL);

  EXPECT_EQ(outcome.result, CRenderManager::BufferWaitResult::STOPPED);
  EXPECT_FALSE(outcome.reservation.IsValid());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
}

TEST(TestRenderManagerQueueAdmission, ReorderedDecoderOutputIsQueuedByPresentationTime)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 6);

  // This is the ownership shape observed with the DV8.4 HLG VAAPI stream:
  // the decoder returns a later PTS before an earlier one. Frame identity and
  // its reserved slot generation remain exactly as produced; only the queue's
  // presentation order changes.
  const auto frame22 = CTestRenderManagerFlushAccess::MakeFrame(2, 22, -516666.0);
  const auto frame23 = CTestRenderManagerFlushAccess::MakeFrame(3, 23, -500000.0);
  const auto frame24 = CTestRenderManagerFlushAccess::MakeFrame(4, 24, 0.0);
  const auto frame25 = CTestRenderManagerFlushAccess::MakeFrame(5, 25, -533333.0);

  for (const auto& frame : {frame22, frame23, frame24, frame25})
  {
    CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);
    EXPECT_EQ(CTestRenderManagerFlushAccess::CommitQueued(manager, frame),
              CTestRenderManagerFlushAccess::TransitionSuccess());
  }

  const auto queued = CTestRenderManagerFlushAccess::QueuedHandles(manager);
  ASSERT_EQ(queued.size(), 4U);
  EXPECT_EQ(queued[0], frame25.handle);
  EXPECT_EQ(queued[1], frame22.handle);
  EXPECT_EQ(queued[2], frame23.handle);
  EXPECT_EQ(queued[3], frame24.handle);

  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  EXPECT_NE(decision.type, KODI::VIDEO::PresentationDecisionType::INVALID_INPUT);
  EXPECT_NE(decision.reason, KODI::VIDEO::PresentationDecisionReason::INVALID_QUEUE_ORDER);

  for (const auto& frame : {frame22, frame23, frame24, frame25})
  {
    const auto queuedPresentation =
        CTestRenderManagerFlushAccess::QueuedPresentation(manager, frame.handle);
    ASSERT_TRUE(queuedPresentation.has_value());
    EXPECT_EQ(queuedPresentation->handle, frame.handle);
    EXPECT_EQ(queuedPresentation->identity.epoch, frame.identity.epoch);
    EXPECT_EQ(queuedPresentation->identity.sequence, frame.identity.sequence);
    EXPECT_EQ(queuedPresentation->identity.timelineGeneration,
              frame.identity.timelineGeneration);
  }
}

TEST(TestRenderManagerSchedulerBoundary, UnchangedSnapshotAppliesExactlyOnce)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(manager,
                                           CTestRenderManagerFlushAccess::MakeFrame(1, 71));

  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StalePresentationState());
}

TEST(TestRenderManagerSchedulerBoundary, QueueMutationBetweenEvaluateAndApplyRejectsWithoutMutation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(1, 81);
  const auto later = CTestRenderManagerFlushAccess::MakeFrame(2, 82, 40.0);
  CTestRenderManagerFlushAccess::SetQueued(manager, first);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  CTestRenderManagerFlushAccess::SetQueued(manager, later);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StalePresentationState());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::Current(manager).handle.HasGeneration());
}

TEST(TestRenderManagerSchedulerBoundary, TimingGenerationChangeRejectsWithoutMutation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(manager,
                                           CTestRenderManagerFlushAccess::MakeFrame(1, 91));
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  clock.SetTimelineGeneration(2);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleTiming());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::Current(manager).handle.HasGeneration());
}

TEST(TestRenderManagerLifecycle, PresentationResetImmediatelyDeliversExactRetirement)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::CALLER_RETAINED);

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 961, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::CALLER_RETAINED);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  manager.ResetPresentation();

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);
  EXPECT_EQ(renderer.retirementNotifications[0].reason,
            RendererRetirementReason::PRESENTATION_RESET);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::RetirementNotificationPending(
          manager, frame.handle));

  // The exact lifetime has already completed. A repeated reset must not
  // duplicate the logical retirement notification.
  manager.ResetPresentation();

  EXPECT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerLifecycle,
     PlatformPresentationResetRetainsCoordinatorWithoutGrantingPhysicalAuthority)
{
  {
    CRecordingOutputCommandWinSystem winSystem;
    winSystem.platformPresentationActivation = true;
    CScopedWinSystemRegistration winSystemRegistration(&winSystem);
    CDVDClock clock;
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
    ASSERT_EQ(CTestRenderManagerFlushAccess::AdoptSdrGuiBaseline(manager).code,
              KODI::VIDEO::OutputCoordinatorResultCode::ADOPTED_BASELINE);
    ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::PresentationTargetSnapshot(manager).active)
        << "coordinator-only adoption is not proof of a physically ACTIVE presentation target";

    manager.ResetPresentation();

    EXPECT_FALSE(CTestRenderManagerFlushAccess::PresentationTargetSnapshot(manager).active);
    EXPECT_TRUE(CTestRenderManagerFlushAccess::ShadowHasActive(manager))
        << "the logical predecessor is retained only as requalification state";
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasAuthorization(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));
    EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
    EXPECT_TRUE(CTestRenderManagerFlushAccess::ShadowRequiresRequalification(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
  }

  // Exercise reset with an actual accepted shadow command as well. The command
  // must be revoked even though no physical presentation target is active.
  {
    CRecordingOutputCommandWinSystem winSystem;
    winSystem.platformPresentationActivation = true;
    CScopedWinSystemRegistration winSystemRegistration(&winSystem);
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    const auto frame = AuthorizeCurrentOutputForRevocationTest(manager, 961);
    ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowHasAuthorization(manager));
    ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));
    ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowPending(manager));
    ASSERT_EQ(CTestRenderManagerFlushAccess::ShadowPending(manager)->state,
              KODI::VIDEO::PendingOutputState::REQUESTED);
    ASSERT_EQ(CTestRenderManagerFlushAccess::ShadowPending(manager)->authorization.handle,
              frame.handle);
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
    ASSERT_FALSE(CTestRenderManagerFlushAccess::PresentationTargetSnapshot(manager).active);

    manager.ResetPresentation();

    EXPECT_FALSE(CTestRenderManagerFlushAccess::PresentationTargetSnapshot(manager).active);
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasAuthorization(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));
    EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
    EXPECT_TRUE(CTestRenderManagerFlushAccess::ShadowRequiresRequalification(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
    const auto retainedPending = CTestRenderManagerFlushAccess::ShadowPending(manager);
    ASSERT_TRUE(retainedPending)
        << "reset may retain the logical REQUESTED predecessor while requalification is pending";
    EXPECT_EQ(retainedPending->state, KODI::VIDEO::PendingOutputState::REQUESTED);
    EXPECT_EQ(retainedPending->authorization.handle, frame.handle)
        << "the retained request is still tied to its original frame, not a new authorization";
  }
}

TEST(TestRenderManagerLifecycle, TimelineResetRejectsByOwnershipWithoutChangingLifecycleAuthority)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 96);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  const uint64_t lifecycleGeneration = CTestRenderManagerFlushAccess::LifecycleGeneration(manager);

  manager.ResetPresentation();

  EXPECT_EQ(CTestRenderManagerFlushAccess::LifecycleGeneration(manager), lifecycleGeneration);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StalePresentationState());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::Current(manager).handle.HasGeneration());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerLifecycle, ReconfigureCreatesNoWorkAndRejectsNewReservation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 97);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  RendererFlushResult incomplete;
  incomplete.slots.push_back(MakeFlushSlot(1, 97, false, false, false, RendererReleaseStatus::PENDING));

  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::RECONFIGURE}, incomplete);
  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  EXPECT_EQ(snapshot->lifecycle, KODI::VIDEO::PresentationLifecycleState::RECONFIGURING);
  EXPECT_EQ(decision.type, KODI::VIDEO::PresentationDecisionType::BLOCKED_RESOURCE);
  EXPECT_EQ(decision.reason, KODI::VIDEO::PresentationDecisionReason::RECONFIGURE);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::NoAction());
  EXPECT_FALSE(manager.ReservePresentation({1, 98, 1}).has_value());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerLifecycle, RepeatedResetIsOwnershipIdempotentAndRetainsIntentOwner)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 99, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::RECOVERY);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);

  manager.ResetPresentation();
  const uint64_t generationAfterReset = CTestRenderManagerFlushAccess::LifecycleGeneration(manager);
  manager.ResetPresentation();

  EXPECT_EQ(CTestRenderManagerFlushAccess::LifecycleGeneration(manager), generationAfterReset);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::Request(manager, frame.handle),
            CRenderManager::PresentationRequestType::RECOVERY);
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 0U);
}

TEST(TestRenderManagerLifecycle, LifecycleTransitionsAndRepeatedRequestsAreGenerationIdempotent)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const uint64_t runningGeneration = CTestRenderManagerFlushAccess::LifecycleGeneration(manager);

  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::RECONFIGURE},
                                       RendererFlushResult{});
  const uint64_t reconfigureGeneration =
      CTestRenderManagerFlushAccess::LifecycleGeneration(manager);
  EXPECT_GT(reconfigureGeneration, runningGeneration);
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::RECONFIGURE},
                                       RendererFlushResult{});
  EXPECT_EQ(CTestRenderManagerFlushAccess::LifecycleGeneration(manager), reconfigureGeneration);
  manager.ResetPresentation();
  EXPECT_EQ(CTestRenderManagerFlushAccess::Lifecycle(manager),
            KODI::VIDEO::PresentationLifecycleState::RECONFIGURING);
  EXPECT_EQ(CTestRenderManagerFlushAccess::LifecycleGeneration(manager), reconfigureGeneration);

  manager.ClosePresentationAdmission();
  const uint64_t shutdownGeneration = CTestRenderManagerFlushAccess::LifecycleGeneration(manager);
  EXPECT_GT(shutdownGeneration, reconfigureGeneration);
  manager.ClosePresentationAdmission();
  EXPECT_EQ(CTestRenderManagerFlushAccess::LifecycleGeneration(manager), shutdownGeneration);
}

TEST(TestRenderManagerLifecycle, FailedConfigureStateCannotRestoreRunning)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::RECONFIGURE},
                                       RendererFlushResult{});

  CTestRenderManagerFlushAccess::SetConfigurationResult(manager, false);

  EXPECT_EQ(CTestRenderManagerFlushAccess::Lifecycle(manager),
            KODI::VIDEO::PresentationLifecycleState::RECONFIGURING);
  EXPECT_FALSE(manager.ReservePresentation({1, 101, 1}).has_value());
}

TEST(TestRenderManagerLifecycle, ShutdownOverridesReconfigureAndSuppressesClockCorrection)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  clock.GetTimingSnapshot();
  clock.SetVsyncAdjust(17.0);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(manager,
                                           CTestRenderManagerFlushAccess::MakeFrame(1, 102));
  const KODI::VIDEO::ClockCorrectionRequest correction{KODI::VIDEO::ClockCorrectionType::ADJUST,
                                                       99.0};
  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager, 40.0, correction);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::RECONFIGURE},
                                       RendererFlushResult{});
  manager.ClosePresentationAdmission();

  EXPECT_EQ(CTestRenderManagerFlushAccess::Lifecycle(manager),
            KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StalePresentationState());
  EXPECT_DOUBLE_EQ(clock.GetVsyncAdjust(), 17.0);
}

TEST(TestRenderManagerLifecycle, ReconfigureCancelsReservationBeforeBackendSubmission)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  VideoPicture picture{};
  picture.identity = {1, 100, 1};
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  CTestRenderManagerFlushAccess::Apply(manager, {RenderFlushReason::RECONFIGURE},
                                       RendererFlushResult{});
  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL, *reservation);

  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::ADMISSION_CLOSED);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
}

TEST(TestRenderManagerLifecycle, StaleLifecycleDecisionCannotMutateReopenedLifetime)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto oldFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 103);
  CTestRenderManagerFlushAccess::SetQueued(manager, oldFrame);
  const auto oldSnapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(oldSnapshot.has_value());
  const auto oldDecision = KODI::VIDEO::EvaluatePresentation(*oldSnapshot);

  manager.ClosePresentationAdmission();
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto newFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 104);
  CTestRenderManagerFlushAccess::SetQueued(manager, newFrame);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *oldSnapshot, oldDecision),
      CTestRenderManagerFlushAccess::StalePresentationState());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, newFrame.handle));
}

TEST(TestRenderManagerLifecycle, ClosedLifecycleStaleReservationCannotCancelNewLifetime)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const VideoPictureIdentity oldIdentity{1, 105, 1};
  const auto oldReservation = manager.ReservePresentation(oldIdentity);
  ASSERT_TRUE(oldReservation.has_value());
  ASSERT_TRUE(manager.CancelPresentation(*oldReservation));
  const VideoPictureIdentity newIdentity{1, 106, 1};
  const auto newReservation = manager.ReservePresentation(newIdentity);
  ASSERT_TRUE(newReservation.has_value());
  manager.ClosePresentationAdmission();

  VideoPicture oldPicture;
  oldPicture.identity = oldIdentity;
  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(oldPicture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL, *oldReservation);

  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::ADMISSION_CLOSED);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *newReservation));
}

TEST(TestRenderManagerSchedulerBoundary,
     SchedulerIdentifiedStaleQueueFrontRetiresAndUnblocksNextFrame)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto stale = CTestRenderManagerFlushAccess::MakeFrame(1, 201, 0.0);
  const auto valid = CTestRenderManagerFlushAccess::MakeFrame(2, 202, 40.0);
  CTestRenderManagerFlushAccess::SetQueued(manager, stale);
  CTestRenderManagerFlushAccess::SetQueued(manager, valid);

  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_EQ(snapshot->queue.size(), 2U);
  snapshot->queue.front().observedGenerationCurrent = false;

  const auto staleDecision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  ASSERT_EQ(staleDecision.type, KODI::VIDEO::PresentationDecisionType::REJECT_STALE);
  ASSERT_TRUE(staleDecision.stale.has_value());
  EXPECT_EQ(staleDecision.stale->role, KODI::VIDEO::PresentationOwnershipRole::QUEUED);
  EXPECT_EQ(staleDecision.stale->unit.handle, stale.handle);
  EXPECT_EQ(staleDecision.stale->unit.identity.sequence, stale.identity.sequence);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, staleDecision),
      CTestRenderManagerFlushAccess::Applied());

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, stale.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsQueued(manager, stale.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 1U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, valid.handle));

  const auto validSnapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(validSnapshot.has_value());
  ASSERT_EQ(validSnapshot->queue.size(), 1U);
  EXPECT_EQ(validSnapshot->queue.front().handle, valid.handle);

  const auto validDecision = KODI::VIDEO::EvaluatePresentation(*validSnapshot);
  EXPECT_EQ(validDecision.type, KODI::VIDEO::PresentationDecisionType::PRESENT);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *validSnapshot, validDecision),
      CTestRenderManagerFlushAccess::Applied());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, valid.handle));

  ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, stale));

  const auto reused = CTestRenderManagerFlushAccess::MakeFrame(1, 203, 80.0);
  CTestRenderManagerFlushAccess::SetQueued(manager, reused);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, reused.handle));

  EXPECT_FALSE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, stale));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, reused.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, valid.handle));
}

TEST(TestRenderManagerSchedulerBoundary,
     SchedulerIdentifiedStaleCurrentRetiresExactCurrentOwnership)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 211, 0.0);
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(2, 212, 40.0);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);

  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(snapshot->current.has_value());
  snapshot->current->observedGenerationCurrent = false;

  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  ASSERT_EQ(decision.type, KODI::VIDEO::PresentationDecisionType::REJECT_STALE);
  ASSERT_TRUE(decision.stale.has_value());
  EXPECT_EQ(decision.stale->role, KODI::VIDEO::PresentationOwnershipRole::CURRENT);
  EXPECT_EQ(decision.stale->unit.handle, current.handle);
  EXPECT_EQ(decision.stale->unit.identity.sequence, current.identity.sequence);

  const auto application = CTestRenderManagerFlushAccess::ApplyValidatedSchedulerDecision(
      manager, *snapshot, decision);
  EXPECT_EQ(application.result, CTestRenderManagerFlushAccess::Applied());
  ASSERT_TRUE(application.revocation);
  EXPECT_EQ(application.revocation->event,
            KODI::VIDEO::VideoAuthorityRevocationEvent::CURRENT_PRESENTATION_LOST);
  EXPECT_EQ(application.revocation->scopes,
            KODI::VIDEO::VideoAuthorityRevocationScope::PRESENTATION |
                KODI::VIDEO::VideoAuthorityRevocationScope::CURRENT_OUTPUT |
                KODI::VIDEO::VideoAuthorityRevocationScope::OUTPUT_SHADOW |
                KODI::VIDEO::VideoAuthorityRevocationScope::PLATFORM_PREPARATION);
  EXPECT_EQ(application.revocation->retirementReason,
            RendererRetirementReason::SCHEDULER_DROPPED);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::Current(manager).handle.HasGeneration());
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 1U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, queued.handle));

  ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, current));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, queued.handle));
}

TEST(TestRenderManagerSchedulerBoundary,
     MalformedStaleDecisionClosesAdmissionWithoutMutatingOwnership)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(1, 221);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);

  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());

  KODI::VIDEO::PresentationDecision malformed;
  malformed.type = KODI::VIDEO::PresentationDecisionType::REJECT_STALE;
  malformed.reason = KODI::VIDEO::PresentationDecisionReason::SUPERSEDED;

  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, malformed),
            CTestRenderManagerFlushAccess::TransitionRejected());

  EXPECT_EQ(CTestRenderManagerFlushAccess::Lifecycle(manager),
            KODI::VIDEO::PresentationLifecycleState::SHUTDOWN);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, queued.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 1U);
  EXPECT_FALSE(manager.ReservePresentation({1, 222, 1}).has_value());
}

TEST(TestRenderManagerSchedulerBoundary,
     ObsoleteMalformedStaleDecisionCannotCloseNewLifecycle)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto oldFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 231);
  CTestRenderManagerFlushAccess::SetQueued(manager, oldFrame);
  const auto oldSnapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(oldSnapshot.has_value());

  manager.ClosePresentationAdmission();
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto newFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 232);
  CTestRenderManagerFlushAccess::SetQueued(manager, newFrame);

  KODI::VIDEO::PresentationDecision malformed;
  malformed.type = KODI::VIDEO::PresentationDecisionType::REJECT_STALE;
  malformed.reason = KODI::VIDEO::PresentationDecisionReason::SUPERSEDED;

  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *oldSnapshot, malformed),
            CTestRenderManagerFlushAccess::StalePresentationState());

  EXPECT_EQ(CTestRenderManagerFlushAccess::Lifecycle(manager),
            KODI::VIDEO::PresentationLifecycleState::RUNNING);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, newFrame.handle));
  EXPECT_TRUE(manager.ReservePresentation({1, 233, 1}).has_value());
}

TEST(TestRenderManagerSchedulerBoundary, StaleSelectedHandleRejectsWithoutMutation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 101);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  const auto replacement = CTestRenderManagerFlushAccess::MakeFrame(1, 102);
  CTestRenderManagerFlushAccess::ReplaceQueuedBackendGeneration(manager, replacement);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleHandle());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::Current(manager).handle.HasGeneration());
}

TEST(TestRenderManagerSchedulerBoundary, SkippedHandlesUseAuthoritativeTransitions)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto skipped = CTestRenderManagerFlushAccess::MakeFrame(1, 111, -80.0);
  const auto selected = CTestRenderManagerFlushAccess::MakeFrame(2, 112, -40.0);
  CTestRenderManagerFlushAccess::SetQueued(manager, skipped);
  CTestRenderManagerFlushAccess::SetQueued(manager, selected);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());

  KODI::VIDEO::PresentationDecision decision;
  decision.type = KODI::VIDEO::PresentationDecisionType::SKIP;
  decision.reason = KODI::VIDEO::PresentationDecisionReason::LATE;
  decision.selected = snapshot->queue[1];
  decision.skipped.push_back(snapshot->queue[0].handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  EXPECT_EQ(CTestRenderManagerFlushAccess::Current(manager).handle, selected.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::Past(manager).handle, skipped.handle);
}

TEST(TestRenderManagerSchedulerBoundary, FailedApplicationPreservesForceIntent)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(manager,
                                           CTestRenderManagerFlushAccess::MakeFrame(1, 121));
  CTestRenderManagerFlushAccess::SetRecoveryIntent(manager, true);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  const uint64_t timingGeneration = clock.GetTimingSnapshot().playbackStateGeneration;
  decision.selected->handle.generation++;

  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleHandle());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::HasRecoveryIntent(manager));
  EXPECT_EQ(clock.GetTimingSnapshot().playbackStateGeneration, timingGeneration);
}

TEST(TestRenderManagerSchedulerBoundary, SuccessfulApplicationConsumesForceIntentOnce)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(manager,
                                           CTestRenderManagerFlushAccess::MakeFrame(1, 131));
  CTestRenderManagerFlushAccess::SetRecoveryIntent(manager, true);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  const auto duplicateDecision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::HasRecoveryIntent(manager));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, duplicateDecision),
      CTestRenderManagerFlushAccess::StaleTiming());
}

TEST(TestRenderManagerOutputPreparation, EveryComponentPublicationOrderPromotesExactly)
{
  std::array<int, 4> order{0, 1, 2, 3};
  size_t permutations{0};
  do
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    const auto frame = ConfigureStage4ACurrent(manager, 810 + permutations);
    const auto publications = MakeStage4APublications(frame);

    for (const int component : order)
      EXPECT_NE(PublishStage4AComponent(manager, publications, component).status,
                KODI::VIDEO::OutputPreparationPublicationStatus::INVALID);

    const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
    ASSERT_TRUE(accepted);
    EXPECT_EQ(accepted->surface.generation, 1U);
    EXPECT_EQ(accepted->metadata.generation, 1U);
    EXPECT_EQ(accepted->metadata.preparedResourceGeneration, 15U);
    EXPECT_EQ(accepted->target.generation, 1U);
    EXPECT_EQ(accepted->target.executionContextGeneration, 7U);
    EXPECT_EQ(accepted->gui.generation, 1U);
    EXPECT_EQ(CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager), 4U);
    ++permutations;
  } while (std::next_permutation(order.begin(), order.end()));
  EXPECT_EQ(permutations, 24U);
}

TEST(TestRenderManagerOutputPreparation,
     AdapterPreparationEnrichmentUsesPhysicalHandoffForEquivalentOutput)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);

  const auto first = ConfigureStage4ACurrent(manager, 8901);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, first, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  const auto initial = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(initial);
  EXPECT_FALSE(initial->preparation);

  // Late adapter facts enrich the immutable command tuple while the existing
  // physical output authorization remains equivalent.
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);

  auto successor = CTestRenderManagerFlushAccess::MakeFrame(
      2, 8902, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), first.colorPolicy);
  CTestRenderManagerFlushAccess::SetQueued(manager, successor);

  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot);
  ASSERT_EQ(snapshot->queue.size(), 1U);

  KODI::VIDEO::PresentationDecision decision;
  decision.type = KODI::VIDEO::PresentationDecisionType::PRESENT;
  decision.reason = KODI::VIDEO::PresentationDecisionReason::DUE;
  decision.selected = snapshot->queue.front();
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());

  ASSERT_EQ(winSystem.commands.size(), 1U);
  const auto& handedOff = winSystem.commands.front();
  EXPECT_GT(handedOff.mailboxGeneration, initial->mailboxGeneration);
  EXPECT_EQ(handedOff.authorization.owner, initial->authorization.owner);
  EXPECT_EQ(handedOff.authorization.identity.epoch, initial->authorization.identity.epoch);
  EXPECT_EQ(handedOff.authorization.identity.sequence, initial->authorization.identity.sequence);
  EXPECT_EQ(handedOff.authorization.identity.timelineGeneration,
            initial->authorization.identity.timelineGeneration);
  EXPECT_EQ(handedOff.authorization.handle, initial->authorization.handle);
  EXPECT_EQ(handedOff.authorization.rendererGeneration,
            initial->authorization.rendererGeneration);
  EXPECT_EQ(handedOff.authorization.displayGeneration,
            initial->authorization.displayGeneration);
  EXPECT_EQ(handedOff.authorization.settingsGeneration,
            initial->authorization.settingsGeneration);
  EXPECT_TRUE(handedOff.preparation);
  EXPECT_EQ(handedOff.authorization.identity.sequence, first.identity.sequence);
  EXPECT_EQ(handedOff.authorization.handle, first.handle);
}

TEST(TestRenderManagerOutputPreparation, StaleAndExactDuplicatePublicationsDoNotRevoke)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager);
  auto publications = MakeStage4APublications(frame);
  for (int component = 0; component < 4; ++component)
    PublishStage4AComponent(manager, publications, component);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  const uint64_t qualification =
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager);

  auto duplicate = publications.metadata;
  duplicate.publicationGeneration = 2;
  const auto duplicateResult = manager.PublishOutputImageDescriptionPreparation(duplicate, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  EXPECT_EQ(duplicateResult.status, KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager),
            qualification);

  auto newerSurface = publications.surface;
  newerSurface.publicationGeneration = 2;
  EXPECT_EQ(manager.PublishOutputSurfacePreparation(newerSurface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED);
  auto staleSurface = publications.surface;
  staleSurface.channelDepth = 12;
  EXPECT_EQ(manager.PublishOutputSurfacePreparation(staleSurface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            KODI::VIDEO::OutputPreparationPublicationStatus::STALE);
  EXPECT_EQ(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager)->surface.channelDepth,
            accepted->surface.channelDepth);
}

TEST(TestRenderManagerOutputPreparation, NewMetadataResourceRetainsSemanticGeneration)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager);
  auto publications = MakeStage4APublications(frame);
  for (int component = 0; component < 4; ++component)
    PublishStage4AComponent(manager, publications, component);

  publications.metadata.publicationGeneration = 2;
  publications.metadata.preparedResourceGeneration = 16;
  const auto result = manager.PublishOutputImageDescriptionPreparation(publications.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  EXPECT_EQ(result.status, KODI::VIDEO::OutputPreparationPublicationStatus::UNCHANGED);
  EXPECT_EQ(result.semanticGeneration, 1U);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->metadata.generation, 1U);
  EXPECT_EQ(accepted->metadata.preparedResourceGeneration, 16U);
}

TEST(TestRenderManagerOutputPreparation, ExactPresentationQualificationsFailClosed)
{
  enum class Corruption
  {
    HANDLE,
    IDENTITY,
    RENDERER,
    TIMELINE,
  };
  for (const Corruption corruption : {Corruption::HANDLE, Corruption::IDENTITY,
                                      Corruption::RENDERER, Corruption::TIMELINE})
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    const auto frame = ConfigureStage4ACurrent(manager, 830 + static_cast<int>(corruption));
    auto publications = MakeStage4APublications(frame);
    if (corruption == Corruption::HANDLE)
      ++publications.target.handle.generation;
    else if (corruption == Corruption::IDENTITY)
      ++publications.target.identity.sequence;
    else if (corruption == Corruption::RENDERER)
      ++publications.target.rendererGeneration;
    else
      ++publications.target.identity.timelineGeneration;

    manager.PublishOutputSurfacePreparation(publications.surface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    manager.PublishOutputImageDescriptionPreparation(publications.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    manager.PublishVideoRenderTargetPreparation(publications.target, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    manager.PublishGuiCompositePreparation(publications.gui, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  }
}

TEST(TestRenderManagerOutputPreparation, StaleTargetCannotReplaceStoredExecutionContext)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager);
  auto publications = MakeStage4APublications(frame);
  publications.target.publicationGeneration = 2;
  for (int component = 0; component < 4; ++component)
    PublishStage4AComponent(manager, publications, component);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);

  auto staleTarget = publications.target;
  staleTarget.publicationGeneration = 1;
  staleTarget.executionContextGeneration = 8;
  const auto result = manager.PublishVideoRenderTargetPreparation(staleTarget, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  EXPECT_EQ(result.status, KODI::VIDEO::OutputPreparationPublicationStatus::STALE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager)
                ->target.executionContextGeneration,
            accepted->target.executionContextGeneration);
}

TEST(TestRenderManagerOutputPreparation, ClosedHighGenerationsCannotPoisonRestartedProducers)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager);
  auto late = MakeStage4APublications(frame);
  late.surface.publicationGeneration = 1000;
  late.metadata.publicationGeneration = 1000;
  late.target.publicationGeneration = 1000;
  late.gui.publicationGeneration = 1000;

  CTestRenderManagerFlushAccess::SetPresentationLifecycleLocked(
      manager, PresentationLifecycleState::RECONFIGURING, false);
  EXPECT_EQ(manager.PublishOutputSurfacePreparation(late.surface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            OutputPreparationPublicationStatus::LIFECYCLE_CLOSED);
  EXPECT_EQ(manager.PublishOutputImageDescriptionPreparation(late.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            OutputPreparationPublicationStatus::LIFECYCLE_CLOSED);
  EXPECT_EQ(manager.PublishVideoRenderTargetPreparation(late.target, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            OutputPreparationPublicationStatus::LIFECYCLE_CLOSED);
  EXPECT_EQ(manager.PublishGuiCompositePreparation(late.gui, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            OutputPreparationPublicationStatus::LIFECYCLE_CLOSED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager), 0U);

  CTestRenderManagerFlushAccess::SetPresentationLifecycleLocked(
      manager, PresentationLifecycleState::RUNNING, true);
  const auto restarted = MakeStage4APublications(frame);
  EXPECT_EQ(manager.PublishOutputSurfacePreparation(restarted.surface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(manager.PublishOutputImageDescriptionPreparation(restarted.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(manager.PublishVideoRenderTargetPreparation(restarted.target, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(manager.PublishGuiCompositePreparation(restarted.gui, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager)).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
}

TEST(TestRenderManagerOutputPreparation, PolicyReplacementBeforeCompletionPreventsPromotion)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager);
  const auto publications = MakeStage4APublications(frame);
  manager.PublishOutputSurfacePreparation(publications.surface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  manager.PublishOutputImageDescriptionPreparation(publications.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  manager.PublishVideoRenderTargetPreparation(publications.target, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));

  auto replacement = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  replacement.settings.rendererPreference = KODI::VIDEO::RendererPreference::DIRECT;
  CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, replacement);
  manager.PublishGuiCompositePreparation(publications.gui, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
}

TEST(TestRenderManagerOutputPreparation, ClosedOrInvalidatedAuthorityCannotBeRestoredLate)
{
  using Lifecycle = KODI::VIDEO::PresentationLifecycleState;
  for (const Lifecycle lifecycle : {Lifecycle::SHUTDOWN, Lifecycle::RECONFIGURING})
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    const auto frame = ConfigureStage4ACurrent(manager, 850 + static_cast<int>(lifecycle));
    const auto publications = MakeStage4APublications(frame);
    manager.PublishOutputSurfacePreparation(publications.surface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    manager.PublishOutputImageDescriptionPreparation(publications.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    manager.PublishVideoRenderTargetPreparation(publications.target, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    CTestRenderManagerFlushAccess::SetPresentationLifecycleLocked(manager, lifecycle, false);
    manager.PublishGuiCompositePreparation(publications.gui, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  }

  {
    CDVDClock admissionClock;
    admissionClock.SetTimelineGeneration(1);
    CRenderManager admissionManager(admissionClock, nullptr);
    const auto admissionFrame = ConfigureStage4ACurrent(admissionManager, 859);
    const auto admissionPublications = MakeStage4APublications(admissionFrame);
    admissionManager.PublishOutputSurfacePreparation(admissionPublications.surface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(admissionManager));
    admissionManager.PublishOutputImageDescriptionPreparation(admissionPublications.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(admissionManager));
    admissionManager.PublishVideoRenderTargetPreparation(admissionPublications.target, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(admissionManager));
    CTestRenderManagerFlushAccess::SetPresentationLifecycleLocked(admissionManager,
                                                                 Lifecycle::RUNNING, false);
    admissionManager.PublishGuiCompositePreparation(admissionPublications.gui, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(admissionManager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(admissionManager));
  }

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 860);
  const auto publications = MakeStage4APublications(frame);
  manager.PublishOutputSurfacePreparation(publications.surface, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  manager.PublishOutputImageDescriptionPreparation(publications.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  manager.PublishVideoRenderTargetPreparation(publications.target, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  clock.SetTimelineGeneration(2);
  manager.PublishGuiCompositePreparation(publications.gui, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
}

TEST(TestRenderManagerOutputPreparation, GenerationExhaustionIsFailureAtomic)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager);
  auto publications = MakeStage4APublications(frame);
  for (int component = 0; component < 4; ++component)
    PublishStage4AComponent(manager, publications, component);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);

  CTestRenderManagerFlushAccess::SetOutputPreparationSemanticGenerations(
      manager, 1, std::numeric_limits<uint64_t>::max(), 1, 1);
  publications.metadata.publicationGeneration = 2;
  publications.metadata.transfer = KODI::VIDEO::OutputColorTransfer::HLG;
  const auto result = manager.PublishOutputImageDescriptionPreparation(publications.metadata, CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  EXPECT_EQ(result.status,
            KODI::VIDEO::OutputPreparationPublicationStatus::GENERATION_EXHAUSTED);
  const auto after = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(after);
  EXPECT_EQ(after->metadata.preparedResourceGeneration,
            accepted->metadata.preparedResourceGeneration);
  EXPECT_EQ(after->metadata.transfer, accepted->metadata.transfer);
}

TEST(TestRenderManagerOutputPreparation,
     TargetLocalCollectorRevocationClassifiesEmptyExactAndRepeatedAuthority)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  using Target = KODI::VIDEO::VideoAuthorityRevocationTarget;

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{
      Event::TIMELINE_INVALIDATION,
      Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
          Scope::PLATFORM_PREPARATION};

  CDVDClock emptyClock;
  emptyClock.SetTimelineGeneration(1);
  CRenderManager empty(emptyClock, nullptr);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          empty),
      1U);

  const auto exactEmpty =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          empty, request, 1);
  EXPECT_EQ(exactEmpty.target, Target::OUTPUT_PREPARATION_COLLECTOR);
  EXPECT_EQ(exactEmpty.outcome, Outcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_EQ(
      exactEmpty.obligation,
      KODI::VIDEO::VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
  EXPECT_FALSE(exactEmpty.cleanup);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          empty),
      2U);

  const auto staleEmptyRepeat =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          empty, request, 1);
  EXPECT_EQ(staleEmptyRepeat.outcome, Outcome::NO_OBLIGATION);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          empty),
      2U);

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 870);
  const auto publications = MakeStage4APublications(frame);

  for (int component = 0; component < 4; ++component)
    PublishStage4AComponent(manager, publications, component);

  ASSERT_EQ(
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager),
      4U);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

  const auto revoked =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          manager, request, 1);
  EXPECT_EQ(revoked.target, Target::OUTPUT_PREPARATION_COLLECTOR);
  EXPECT_EQ(revoked.outcome, Outcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_EQ(
      revoked.obligation,
      KODI::VIDEO::VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
  EXPECT_FALSE(revoked.cleanup);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      2U);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager),
      0U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

  const auto staleRepeat =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          manager, request, 1);
  EXPECT_EQ(staleRepeat.outcome, Outcome::NO_OBLIGATION);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      2U);

  const auto exactNewLifetime =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          manager, request, 2);
  EXPECT_EQ(
      exactNewLifetime.outcome,
      Outcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_EQ(
      exactNewLifetime.obligation,
      KODI::VIDEO::VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      3U);

  const auto staleNewLifetimeRepeat =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          manager, request, 2);
  EXPECT_EQ(staleNewLifetimeRepeat.outcome, Outcome::NO_OBLIGATION);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      3U);
}

TEST(TestRenderManagerOutputPreparation,
     StaleCollectorRevocationPreservesNewerAuthority)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{
      Event::TIMELINE_INVALIDATION,
      Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
          Scope::PLATFORM_PREPARATION};

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);

  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  ASSERT_EQ(
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          manager, request, 1)
          .outcome,
      Outcome::LOGICAL_AUTHORITY_REVOKED);

  ASSERT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      2U);

  auto newer = CTestRenderManagerFlushAccess::OutputPreparation(
      KODI::VIDEO::OutputEncoding::SDR_BT709);
  CTestRenderManagerFlushAccess::SetOutputPreparation(manager, newer);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

  const auto stale =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          manager, request, 1);

  EXPECT_EQ(stale.outcome, Outcome::NO_OBLIGATION);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      2U);

  const auto retained =
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(retained);
  EXPECT_EQ(
      retained->target.encoding,
      KODI::VIDEO::OutputEncoding::SDR_BT709);

  const auto exact =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          manager, request, 2);
  EXPECT_EQ(exact.outcome, Outcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      3U);
}

TEST(TestRenderManagerOutputPreparation,
     TargetLocalCollectorRevocationCoversEveryMappedEvent)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  const std::array<KODI::VIDEO::VideoAuthorityRevocationRequest, 10> requests{{
      {Event::TIMELINE_INVALIDATION,
       Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
           Scope::PLATFORM_PREPARATION},
      {Event::SHUTDOWN,
       Scope::PRESENTATION | Scope::ADMISSION | Scope::CURRENT_OUTPUT |
           Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION},
      {Event::OWNERSHIP_CONTAINMENT,
       Scope::PRESENTATION | Scope::ADMISSION | Scope::CURRENT_OUTPUT |
           Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION},
      {Event::RENDERER_RECONFIGURE,
       Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
           Scope::PLATFORM_PREPARATION | Scope::POLICY_QUALIFICATION},
      {Event::COLOR_POLICY_CHANGE,
       Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
           Scope::PLATFORM_PREPARATION | Scope::POLICY_QUALIFICATION},
      {Event::OUTPUT_ADAPTER_CHANGE,
       Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
           Scope::PLATFORM_PREPARATION | Scope::OUTPUT_TRANSITION},
      {Event::PLATFORM_CAPABILITY_LOSS,
       Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
           Scope::PLATFORM_PREPARATION},
      {Event::SURFACE_REPLACEMENT,
       Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
           Scope::PLATFORM_PREPARATION},
      {Event::FLUSH_PRESERVE,
       Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
           Scope::PLATFORM_PREPARATION | Scope::POLICY_QUALIFICATION},
      {Event::FLUSH_INVALIDATE,
       Scope::PRESENTATION | Scope::CURRENT_OUTPUT |
           Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION |
           Scope::POLICY_QUALIFICATION},
  }};

  for (const auto& request : requests)
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);

    CTestRenderManagerFlushAccess::SetOutputPreparation(
        manager, CTestRenderManagerFlushAccess::OutputPreparation());

    const auto result =
        CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
            manager, request, 1);

    EXPECT_EQ(result.outcome, Outcome::LOGICAL_AUTHORITY_REVOKED)
        << KODI::VIDEO::ToString(request.event);
    EXPECT_FALSE(result.cleanup)
        << KODI::VIDEO::ToString(request.event);
    EXPECT_FALSE(
        CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager))
        << KODI::VIDEO::ToString(request.event);
    EXPECT_EQ(
        CTestRenderManagerFlushAccess::
            OutputPreparationCollectorGeneration(manager),
        2U)
        << KODI::VIDEO::ToString(request.event);
  }

  CDVDClock excludedClock;
  excludedClock.SetTimelineGeneration(1);
  CRenderManager excluded(excludedClock, nullptr);

  CTestRenderManagerFlushAccess::SetOutputPreparation(
      excluded, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto excludedResult =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          excluded,
          {Event::PRESENTATION_RESET,
           Scope::PRESENTATION | Scope::CURRENT_OUTPUT |
               Scope::OUTPUT_SHADOW},
          1);

  EXPECT_EQ(excludedResult.outcome, Outcome::FAILED);
  EXPECT_EQ(
      excludedResult.failureReason,
      KODI::VIDEO::VideoAuthorityTargetFailureReason::INVALID_RESULT);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(excluded));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          excluded),
      1U);
}

TEST(TestRenderManagerOutputPreparation,
     CollectorGenerationExhaustionFailsClosed)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  constexpr uint64_t maximum =
      std::numeric_limits<uint64_t>::max();

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 871);
  const auto publications = MakeStage4APublications(frame);

  for (int component = 0; component < 4; ++component)
    PublishStage4AComponent(manager, publications, component);

  ASSERT_EQ(
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager),
      4U);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

  CTestRenderManagerFlushAccess::SetOutputPreparationCollectorGeneration(
      manager, maximum);

  const auto result =
      CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
          manager,
          {Event::TIMELINE_INVALIDATION,
           Scope::PRESENTATION | Scope::CURRENT_OUTPUT |
               Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION},
          maximum);

  EXPECT_EQ(result.outcome, Outcome::FAILED);
  EXPECT_EQ(
      result.failureReason,
      KODI::VIDEO::VideoAuthorityTargetFailureReason::
          LOGICAL_MUTATION_FAILED);
  EXPECT_FALSE(result.cleanup);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      maximum);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager),
      4U);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
}

TEST(
    TestRenderManagerOutputPreparation,
    CopiedPublicationsFromRevokedCollectorLifetimeAreRejected100Times)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  using Status = KODI::VIDEO::OutputPreparationPublicationStatus;

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{
      Event::TIMELINE_INVALIDATION,
      Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
          Scope::PLATFORM_PREPARATION};

  for (int iteration = 0; iteration < 100; ++iteration)
  {
    SCOPED_TRACE(iteration);

    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);

    const auto frame =
        ConfigureStage4ACurrent(manager, 900 + iteration);
    const auto copiedBeforeRevocation =
        MakeStage4APublications(frame);

    const uint64_t oldGeneration =
        CTestRenderManagerFlushAccess::
            OutputPreparationCollectorGeneration(manager);

    ASSERT_EQ(
        CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(
            manager),
        0U);
    ASSERT_FALSE(
        CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

    const auto revoked =
        CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
            manager, request, oldGeneration);

    ASSERT_EQ(revoked.outcome, Outcome::LOGICAL_AUTHORITY_REVOKED);

    const uint64_t newGeneration =
        CTestRenderManagerFlushAccess::
            OutputPreparationCollectorGeneration(manager);

    ASSERT_EQ(newGeneration, oldGeneration + 1);

    EXPECT_EQ(
        manager
            .PublishOutputSurfacePreparation(
                copiedBeforeRevocation.surface, oldGeneration)
            .status,
        Status::STALE);
    EXPECT_EQ(
        manager
            .PublishOutputImageDescriptionPreparation(
                copiedBeforeRevocation.metadata, oldGeneration)
            .status,
        Status::STALE);
    EXPECT_EQ(
        manager
            .PublishVideoRenderTargetPreparation(
                copiedBeforeRevocation.target, oldGeneration)
            .status,
        Status::STALE);
    EXPECT_EQ(
        manager
            .PublishGuiCompositePreparation(
                copiedBeforeRevocation.gui, oldGeneration)
            .status,
        Status::STALE);

    EXPECT_EQ(
        CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(
            manager),
        0U);
    EXPECT_FALSE(
        CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

    EXPECT_EQ(
        manager
            .PublishOutputSurfacePreparation(
                copiedBeforeRevocation.surface, newGeneration)
            .status,
        Status::PUBLISHED);
    EXPECT_EQ(
        manager
            .PublishOutputImageDescriptionPreparation(
                copiedBeforeRevocation.metadata, newGeneration)
            .status,
        Status::PUBLISHED);
    EXPECT_EQ(
        manager
            .PublishVideoRenderTargetPreparation(
                copiedBeforeRevocation.target, newGeneration)
            .status,
        Status::PUBLISHED);
    EXPECT_EQ(
        manager
            .PublishGuiCompositePreparation(
                copiedBeforeRevocation.gui, newGeneration)
            .status,
        Status::PUBLISHED);

    EXPECT_EQ(
        CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(
            manager),
        4U);
    EXPECT_TRUE(
        CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  }
}

TEST(
    TestRenderManagerOutputPreparation,
    NewCollectorLifetimeSurvivesLateOldPublication100Times)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  using Status = KODI::VIDEO::OutputPreparationPublicationStatus;

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{
      Event::SURFACE_REPLACEMENT,
      Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
          Scope::PLATFORM_PREPARATION};

  for (int iteration = 0; iteration < 100; ++iteration)
  {
    SCOPED_TRACE(iteration);

    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);

    const auto frame =
        ConfigureStage4ACurrent(manager, 1100 + iteration);

    const auto oldCopiedPublication =
        MakeStage4APublications(frame);

    auto newerPublication = oldCopiedPublication;
    newerPublication.surface.publicationGeneration += 1;
    newerPublication.metadata.publicationGeneration += 1;
    newerPublication.target.publicationGeneration += 1;
    newerPublication.gui.publicationGeneration += 1;

    const uint64_t oldGeneration =
        CTestRenderManagerFlushAccess::
            OutputPreparationCollectorGeneration(manager);

    ASSERT_EQ(
        CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
            manager, request, oldGeneration)
            .outcome,
        Outcome::LOGICAL_AUTHORITY_REVOKED);

    const uint64_t newGeneration =
        CTestRenderManagerFlushAccess::
            OutputPreparationCollectorGeneration(manager);

    ASSERT_EQ(
        manager
            .PublishOutputSurfacePreparation(
                newerPublication.surface, newGeneration)
            .status,
        Status::PUBLISHED);

    ASSERT_EQ(
        CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(
            manager),
        1U);

    EXPECT_EQ(
        manager
            .PublishOutputSurfacePreparation(
                oldCopiedPublication.surface, oldGeneration)
            .status,
        Status::STALE);

    EXPECT_EQ(
        CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(
            manager),
        1U);

    EXPECT_EQ(
        manager
            .PublishOutputImageDescriptionPreparation(
                newerPublication.metadata, newGeneration)
            .status,
        Status::PUBLISHED);
    EXPECT_EQ(
        manager
            .PublishVideoRenderTargetPreparation(
                newerPublication.target, newGeneration)
            .status,
        Status::PUBLISHED);
    EXPECT_EQ(
        manager
            .PublishGuiCompositePreparation(
                newerPublication.gui, newGeneration)
            .status,
        Status::PUBLISHED);

    const auto accepted =
        CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);

    ASSERT_TRUE(accepted);
    EXPECT_EQ(
        CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(
            manager),
        4U);

    EXPECT_EQ(
        manager
            .PublishGuiCompositePreparation(
                oldCopiedPublication.gui, oldGeneration)
            .status,
        Status::STALE);

    const auto retained =
        CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);

    ASSERT_TRUE(retained);
    EXPECT_EQ(
        retained->surface.generation,
        accepted->surface.generation);
    EXPECT_EQ(
        retained->metadata.generation,
        accepted->metadata.generation);
    EXPECT_EQ(
        retained->target.generation,
        accepted->target.generation);
    EXPECT_EQ(
        retained->gui.generation,
        accepted->gui.generation);
  }
}

TEST(
    TestRenderManagerOutputPreparation,
    InvalidCollectorPublicationGenerationFailsWithoutMutation)
{
  using Status = KODI::VIDEO::OutputPreparationPublicationStatus;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);

  const auto frame = ConfigureStage4ACurrent(manager, 1300);
  const auto publications = MakeStage4APublications(frame);

  const auto result =
      manager.PublishOutputSurfacePreparation(publications.surface, 0);

  EXPECT_EQ(result.status, Status::INVALID);
  EXPECT_EQ(result.semanticGeneration, 0U);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(
          manager),
      0U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
}

TEST(TestRenderManagerOutputShadow, OnlyExactSuccessfulCurrentPromotionAuthorizes)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 301, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));

  CTestRenderManagerFlushAccess::SetSubmitting(manager, frame);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, frame, 1));
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, frame, 1));

  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot);
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowPending(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::ShadowPending(manager)->authorization.handle,
            frame.handle);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
}

TEST(TestRenderManagerSchedulerBoundary, BackendShadowCannotRevokeAuthoritativePresentation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 601, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL);

  CTestRenderManagerFlushAccess::SetQueued(manager, frame);

  // Backend correlation is physical bookkeeping only. Deliberately make it
  // disagree with the authoritative logical slot to verify that scheduler
  // presentation authority remains exclusively in RenderManager.
  CTestRenderManagerFlushAccess::SetBackendHandle(
      manager, frame.handle.index, RenderFrameHandle{frame.handle.index,
                                                     frame.handle.generation + 1});

  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_EQ(snapshot->queue.size(), 1U);

  EXPECT_TRUE(snapshot->queue.front().observedGenerationCurrent);
  EXPECT_EQ(snapshot->queue.front().handle, frame.handle);

  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  ASSERT_TRUE(decision.selected.has_value());
  EXPECT_EQ(decision.selected->handle, frame.handle);

  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));
}

TEST(TestRenderManagerOutputShadow, NonCurrentAndStalePresentationsCannotAuthorize)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto policy = AuthoritativeOutputPolicy(manager);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(
      1, 311, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      policy);
  const auto past = CTestRenderManagerFlushAccess::MakeFrame(
      2, 312, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      policy);
  const auto retiring = CTestRenderManagerFlushAccess::MakeFrame(
      3, 313, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      policy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetPast(manager, past);
  CTestRenderManagerFlushAccess::SetRetiring(manager, retiring);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, current, 1));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, past, 1));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, retiring, 1));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, current, 2));
  auto wrongIdentity = current;
  ++wrongIdentity.identity.sequence;
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, wrongIdentity, 1));
  auto staleHandle = current;
  ++staleHandle.handle.generation;
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, staleHandle, 1));

  const auto freeFrame = CTestRenderManagerFlushAccess::MakeFrame(
      4, 314, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      policy);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, freeFrame, 1));
}

TEST(TestRenderManagerOutputShadow, BackendShadowCannotRevokeCurrentAuthorization)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 602, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));

  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);

  // Physical/backend correlation must not participate in logical output
  // authorization once RenderManager owns this exact current presentation.
  CTestRenderManagerFlushAccess::SetBackendHandle(
      manager, frame.handle.index, RenderFrameHandle{frame.handle.index,
                                                     frame.handle.generation + 1});

  EXPECT_TRUE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, frame, 1));

  auto wrongIdentity = frame;
  ++wrongIdentity.identity.sequence;
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, wrongIdentity, 1));

  auto staleHandle = frame;
  ++staleHandle.handle.generation;
  EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, staleHandle, 1));
}

TEST(TestRenderManagerOutputShadow, InvalidPolicyQualificationCannotAuthorize)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto expectRejected = [&](KODI::VIDEO::VideoColorPolicyResult policy, int index)
  {
    const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
        index, 400 + index, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
        CRenderManager::PresentationRequestType::NORMAL,
        CTestRenderManagerFlushAccess::SourceState(), policy);
    CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
    EXPECT_FALSE(CTestRenderManagerFlushAccess::OutputAuthorization(manager, frame, 1));
  };

  auto policy = AuthoritativeOutputPolicy(manager);
  policy.rendererGeneration = 0;
  expectRejected(policy, 1);
  policy = AuthoritativeOutputPolicy(manager);
  ++policy.displayGeneration;
  expectRejected(policy, 2);
  policy = AuthoritativeOutputPolicy(manager);
  policy.settingsGeneration = 0;
  expectRejected(policy, 3);
  policy = AuthoritativeOutputPolicy(manager);
  policy.disposition = KODI::VIDEO::PolicyDisposition::UNSUPPORTED;
  expectRejected(policy, 4);

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  policy = AuthoritativeOutputPolicy(manager);
  policy.desiredOutput = {};
  expectRejected(policy, 1);
}

TEST(TestRenderManagerOutputShadow, CancelledRealReservationCannotAuthorize)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const VideoPictureIdentity identity{1, 451, 1};
  const auto reservation = manager.ReservePresentation(identity);
  ASSERT_TRUE(reservation);
  ASSERT_TRUE(manager.CancelPresentation(*reservation));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
}

TEST(TestRenderManagerOutputShadow, AdapterPublicationInvalidatesUndrainedAuthorization)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 461, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));

  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
}

TEST(TestRenderManagerOutputShadow, PlatformCapabilityLossRevokesOutputWithoutRetiringFrame)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = AuthorizeCurrentOutputForRevocationTest(manager, 709);

  manager.NotifyPlatformCapabilityLoss();

  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));
}

TEST(TestRenderManagerOutputShadow, SurfaceReplacementRevokesOutputWithoutRetiringFrame)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = AuthorizeCurrentOutputForRevocationTest(manager, 710);
  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);

  manager.NotifySurfaceReplacement();

  // The replacement invalidation is drained before the exact successor is
  // published. The successor must then be consumed immediately; it may lack
  // adapter preparation, but its immutable transport is current for later
  // exact producer collection.
  const auto successor = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(successor);
  EXPECT_GT(successor->mailboxGeneration, 1U);
  EXPECT_GT(successor->qualificationGeneration, 1U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_EQ(winSystem.commands.front().mailboxGeneration, successor->mailboxGeneration);
  EXPECT_EQ(winSystem.commands.front().qualificationGeneration,
            successor->qualificationGeneration);
  EXPECT_EQ(winSystem.commands.front().authorization.owner, successor->authorization.owner);
  EXPECT_EQ(winSystem.commands.front().authorization.identity.epoch,
            successor->authorization.identity.epoch);
  EXPECT_EQ(winSystem.commands.front().authorization.identity.sequence,
            successor->authorization.identity.sequence);
  EXPECT_EQ(winSystem.commands.front().authorization.identity.timelineGeneration,
            successor->authorization.identity.timelineGeneration);
  EXPECT_EQ(winSystem.commands.front().authorization.handle.index,
            successor->authorization.handle.index);
  EXPECT_EQ(winSystem.commands.front().authorization.handle.generation,
            successor->authorization.handle.generation);
  EXPECT_EQ(winSystem.commands.front().authorization.rendererGeneration,
            successor->authorization.rendererGeneration);
  EXPECT_EQ(winSystem.commands.front().authorization.displayGeneration,
            successor->authorization.displayGeneration);
  EXPECT_EQ(winSystem.commands.front().authorization.settingsGeneration,
            successor->authorization.settingsGeneration);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));
}

TEST(TestRenderManagerOutputShadow,
     StaleDeferredPhysicalCommandIsTerminalAndDoesNotBlockSuccessor)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CRecordingOutputCommandWinSystem winSystem;
  winSystem.deliveryStatusSequence = {CurrentOutputAuthorizationCommandDeliveryStatus::STALE,
                                      CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED};
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);

  const OutputTransitionCorrelation deferral{{91}, 4};
  ASSERT_TRUE(CTestRenderManagerFlushAccess::BeginOutputActivationDeferral(manager, deferral));
  CurrentOutputAuthorizationCommand obsolete;
  obsolete.authorization = {OutputAuthorizationOwner::PRESENTATION,
                            {2, 18, 3},
                            {3, 18},
                            1,
                            1,
                            1,
                            std::nullopt};
  const auto colorPolicy = AuthoritativeOutputPolicy(manager, OutputEncoding::SDR_BT709);
  obsolete.policy = {colorPolicy.desiredOutput,
                     colorPolicy.rendererGeneration,
                     colorPolicy.displayGeneration,
                     colorPolicy.settingsGeneration,
                     colorPolicy.outputEnvironment,
                     colorPolicy.execution,
                     colorPolicy.safeFallbackExecution};
  obsolete.authorization.rendererGeneration = obsolete.policy.rendererGeneration;
  obsolete.authorization.displayGeneration = obsolete.policy.displayGeneration;
  obsolete.authorization.settingsGeneration = obsolete.policy.settingsGeneration;
  EXPECT_EQ(CTestRenderManagerFlushAccess::PublishDeferredOutputCommand(manager, obsolete),
            CurrentOutputMailboxResult::DEFERRED);

  auto successor = obsolete;
  successor.authorization.identity.sequence = 19;
  successor.authorization.handle.generation = 19;
  EXPECT_EQ(CTestRenderManagerFlushAccess::PublishDeferredOutputCommand(manager, successor),
            CurrentOutputMailboxResult::DEFERRED);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::EndOutputActivationDeferral(manager, deferral));

  const auto queuedObsolete = CTestRenderManagerFlushAccess::OutputMailboxEvent(manager);
  ASSERT_TRUE(queuedObsolete);
  ASSERT_TRUE(queuedObsolete->requiresPlatformHandoff);
  ASSERT_TRUE(queuedObsolete->command);
  EXPECT_EQ(queuedObsolete->command->mailboxGeneration, 1U);
  EXPECT_EQ(queuedObsolete->qualificationGeneration, 1U);

  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);

  ASSERT_EQ(winSystem.commands.size(), 2U);
  EXPECT_EQ(winSystem.commands[0].mailboxGeneration, queuedObsolete->command->mailboxGeneration);
  EXPECT_EQ(winSystem.commands[0].authorization.identity.sequence, 18U);
  EXPECT_EQ(winSystem.commands[1].authorization.identity.sequence, 19U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
  const auto nextEvent = CTestRenderManagerFlushAccess::OutputMailboxEvent(manager);
  EXPECT_FALSE(nextEvent)
      << "a terminal STALE handoff must consume only its exact FIFO entry and allow the next "
         "authorized command to progress";

  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  EXPECT_EQ(winSystem.commands.size(), 2U)
      << "a consumed stale command must not be delivered again on a later mailbox drain";
}

TEST(TestRenderManagerOutputShadow,
     DeferredInvalidationDrainsAfterActivationProgressWithoutOvertakingSuccessor)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CRecordingOutputCommandWinSystem winSystem;
  winSystem.platformPresentationActivation = true;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  const auto frame = AuthorizeCurrentOutputForRevocationTest(manager, 714);
  const auto correlation = CTestRenderManagerFlushAccess::ShadowPendingCorrelation(manager);
  ASSERT_TRUE(correlation);

  // Begin the exact mailbox deferral through the test seam to isolate drain ordering from Vulkan
  // setup. This does not qualify physical output activation; it exercises the production mailbox
  // and observer after the activation owner has established the deferral state.
  ASSERT_TRUE(CTestRenderManagerFlushAccess::BeginOutputActivationDeferral(manager, *correlation));
  const auto observerQualificationBefore =
      CTestRenderManagerFlushAccess::OutputShadowObserverQualification(manager);
  const auto observerGenerationBefore =
      CTestRenderManagerFlushAccess::OutputShadowObserverGeneration(manager);

  manager.NotifySurfaceReplacement();
  const auto heldInvalidation = CTestRenderManagerFlushAccess::OutputMailboxEvent(manager);
  ASSERT_TRUE(heldInvalidation);
  ASSERT_EQ(heldInvalidation->type, CurrentOutputMailboxEventType::INVALIDATION);
  const uint64_t heldQualification = heldInvalidation->qualificationGeneration;
  ASSERT_GE(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 2U)
      << "the exact invalidation and its newer video-intent successor remain FIFO queued";

  // An owner pass while activation is still unresolved neither consumes the head nor loops on
  // it. The command behind the invalidation cannot overtake it or serve as its release event.
  manager.ServiceOutputShadowMailbox();
  const auto stillHeld = CTestRenderManagerFlushAccess::OutputMailboxEvent(manager);
  ASSERT_TRUE(stillHeld);
  EXPECT_EQ(stillHeld->type, CurrentOutputMailboxEventType::INVALIDATION);
  EXPECT_EQ(stillHeld->qualificationGeneration, heldQualification);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowObserverQualification(manager),
            observerQualificationBefore);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowObserverGeneration(manager),
            observerGenerationBefore)
      << "a held entry must not call CommitPrepared during the same owner pass";
  EXPECT_TRUE(winSystem.commands.empty());

  // Activation settlement is performed by the independent persistent transition service. It
  // succeeds even though the successor command is behind the invalidation; the service does not
  // consume the event or dispatch recursively. The next normal owner pass drains it.
  ASSERT_TRUE(CTestRenderManagerFlushAccess::EndOutputTransitionServiceDeferral(manager,
                                                                                *correlation));
  const auto headAfterSettlement = CTestRenderManagerFlushAccess::OutputMailboxEvent(manager);
  ASSERT_TRUE(headAfterSettlement);
  EXPECT_EQ(headAfterSettlement->type, CurrentOutputMailboxEventType::INVALIDATION);
  EXPECT_EQ(headAfterSettlement->qualificationGeneration, heldQualification);
  manager.ServiceOutputShadowMailbox();

  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowObserverQualification(manager),
            heldQualification);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowObserverGeneration(manager),
            observerGenerationBefore + 2)
      << "the held invalidation and its FIFO successor command are each committed once";
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_EQ(winSystem.commands.front().authorization.identity.epoch,
            frame.identity.epoch);
  EXPECT_EQ(winSystem.commands.front().qualificationGeneration, heldQualification);

  manager.ServiceOutputShadowMailbox();
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowObserverQualification(manager),
            heldQualification);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowObserverGeneration(manager),
            observerGenerationBefore + 2);
  EXPECT_EQ(winSystem.commands.size(), 1U)
      << "the committed invalidation and successor must not be repeated on later owner passes";
}

TEST(TestRenderManagerOutputShadow,
     HeldInvalidationCannotWaitForMailboxSuccessorToSettleActivation)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CRecordingOutputCommandWinSystem winSystem;
  winSystem.platformPresentationActivation = true;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  static_cast<void>(AuthorizeCurrentOutputForRevocationTest(manager, 715));
  const auto correlation = CTestRenderManagerFlushAccess::ShadowPendingCorrelation(manager);
  ASSERT_TRUE(correlation);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::BeginOutputActivationDeferral(manager, *correlation));

  manager.NotifySurfaceReplacement();
  const auto heldInvalidation = CTestRenderManagerFlushAccess::OutputMailboxEvent(manager);
  ASSERT_TRUE(heldInvalidation);
  ASSERT_EQ(heldInvalidation->type, CurrentOutputMailboxEventType::INVALIDATION);
  ASSERT_GE(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 2U);

  // The successor command is behind the invalidation and cannot serve as the activation
  // completion that releases it. If settlement depended on draining that FIFO item, this
  // ordering would deadlock. The production transition service settles the correlation directly.
  manager.ServiceOutputShadowMailbox();
  auto head = CTestRenderManagerFlushAccess::OutputMailboxEvent(manager);
  ASSERT_TRUE(head);
  EXPECT_EQ(head->qualificationGeneration, heldInvalidation->qualificationGeneration);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::EndOutputTransitionServiceDeferral(manager,
                                                                                *correlation));
  head = CTestRenderManagerFlushAccess::OutputMailboxEvent(manager);
  ASSERT_TRUE(head);
  EXPECT_EQ(head->qualificationGeneration, heldInvalidation->qualificationGeneration);

  manager.ServiceOutputShadowMailbox();
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_EQ(winSystem.commands.front().qualificationGeneration,
            heldInvalidation->qualificationGeneration);
}

TEST(TestRenderManagerOutputShadow, SurfaceReplacementDoesNotCreateShadowSuccessBeforeHandoff)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = AuthorizeCurrentOutputForRevocationTest(manager, 711);
  CRecordingOutputCommandWinSystem winSystem;
  winSystem.accept = false;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);

  manager.NotifySurfaceReplacement();

  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));
}

TEST(TestRenderManagerColorPolicySnapshot,
     UnavailableDisplayAuthorityPreservesIndependentGuiPolicyFacts)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);

  CRecordingOutputCommandWinSystem winSystem;
  winSystem.displayQuery.status = DisplayCapabilityQueryStatus::AUTHORITY_UNAVAILABLE;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);

  const auto candidate =
      CTestRenderManagerFlushAccess::BuildColorPolicySnapshotCandidate(manager);

  ASSERT_TRUE(candidate.hasOutputEnvironment);

  // Display capability authority remains explicitly unavailable. Independent
  // Kodi-owned policy facts must not manufacture or upgrade display authority.
  EXPECT_EQ(candidate.outputEnvironment.displayQuery.status,
            DisplayCapabilityQueryStatus::AUTHORITY_UNAVAILABLE);
  EXPECT_EQ(candidate.display.capabilityQueryStatus,
            DisplayCapabilityQueryStatus::AUTHORITY_UNAVAILABLE);
  EXPECT_FALSE(candidate.display.hdrEnabled);
  EXPECT_FALSE(candidate.display.pqBt2020);

  // Range and GUI reference white are separate settings/policy authorities.
  // They remain usable even when display capability discovery is unavailable.
  EXPECT_EQ(candidate.outputEnvironment.rangeStatus,
            OutputEnvironmentFactStatus::AVAILABLE);
  EXPECT_TRUE(candidate.outputEnvironment.range.has_value());
  EXPECT_EQ(candidate.outputEnvironment.guiReferenceWhiteStatus,
            OutputEnvironmentFactStatus::AVAILABLE);
  ASSERT_TRUE(candidate.outputEnvironment.guiReferenceWhiteNits.has_value());
  EXPECT_GT(*candidate.outputEnvironment.guiReferenceWhiteNits, 0.0F);
  EXPECT_NE(candidate.outputEnvironment.guiReferenceWhiteProvenance,
            GuiReferenceWhiteProvenance::NONE);
  EXPECT_TRUE(candidate.outputEnvironment.HasAuthoritativeGuiFacts());
}

TEST(TestRenderManagerOutputShadow, SurfaceReplacementProductionSignalDispatchesExactSuccessor)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = AuthorizeCurrentOutputForRevocationTest(manager, 712);
  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  auto registration = winSystem.RegisterOnOutputAuthorityInvalidation(
      [&manager](const CWinSystemBase::OutputAuthorityInvalidationEvent& event)
      { CVideoPlayerAuthorityRouterProbe::Dispatch(manager, event); });

  // This is the production signal route used by CVideoPlayer's Wayland
  // registration, not a direct test-only call to NotifySurfaceReplacement.
  winSystem.EmitOutputAuthorityInvalidation(
      CWinSystemBase::OutputAuthorityInvalidation::SURFACE_REPLACEMENT);

  const auto successor = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(successor);
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_EQ(winSystem.commands.front().mailboxGeneration, successor->mailboxGeneration);
  EXPECT_EQ(winSystem.commands.front().qualificationGeneration,
            successor->qualificationGeneration);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));
}

TEST(TestRenderManagerOutputShadow, SurfaceReplacementPendingHandoffStillDrainsExactSuccessor)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = AuthorizeCurrentOutputForRevocationTest(manager, 713);
  CRecordingOutputCommandWinSystem winSystem;
  winSystem.deliveryStatus =
      KODI::VIDEO::CurrentOutputAuthorizationCommandDeliveryStatus::PENDING;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);

  manager.NotifySurfaceReplacement();

  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));
}

TEST(TestRenderManagerOutputShadow,
     RepeatedCanonicalIdleSdrRequestPreservesTransferredExactCommand)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;
  const auto published = CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);
  ASSERT_TRUE(published.outputEnvironment.HasAuthoritativeGuiFacts());

  const auto request = CTestRenderManagerFlushAccess::IdleSdrAuthorization(manager);
  ASSERT_TRUE(request);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputCommand(manager, *request));
  const auto exactPending = CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(exactPending);
  SystemNeutralOutputCompletionLedger ledger;
  ASSERT_EQ(ledger.Prepare(*exactPending), SystemNeutralOutputCompletionLedgerResult::PREPARED);
  ASSERT_EQ(ledger.Accept(*exactPending), SystemNeutralOutputCompletionLedgerResult::ACCEPTED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::TransferIdleSdr(manager, *exactPending),
            CurrentOutputMailboxResult::TRANSFERRED_TO_PLATFORM);

  // A repeated CloseFile/UnInit path sees terminal player-local transfer and does not publish
  // another mailbox command.
  EXPECT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
  EXPECT_EQ(ledger.Complete(*exactPending, true),
            SystemNeutralOutputCompletionLedgerResult::COMPLETED_SUCCESS);

  // A later duplicate stop remains idempotent after physical terminal delivery.
  EXPECT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));
}

TEST(TestRenderManagerOutputShadow,
     SurfaceReplacementRequalifiesTransferredIdleSdrAfterVideoPlayerClose)
{
  using namespace KODI::VIDEO;

  CScopedJobManagerRegistration registeredJobManager;
  CRecordingOutputCommandWinSystem winSystem;
  winSystem.deliveryStatusSequence = {
      CurrentOutputAuthorizationCommandDeliveryStatus::PENDING,
      CurrentOutputAuthorizationCommandDeliveryStatus::ACCEPTED};
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  auto completionLedger = std::make_shared<SystemNeutralOutputCompletionLedger>();
  winSystem.SetSystemNeutralOutputCompletionLedger(completionLedger);

  CTestPlayerCallback playerCallback;
  CTestVideoPlayerForIdleCompletion player(playerCallback);
  auto& manager = player.RenderManagerForTest();
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots)
                  .outputEnvironment.HasAuthoritativeGuiFacts());

  ASSERT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  ASSERT_EQ(winSystem.commands.size(), 1U);
  const auto replaced = winSystem.commands.front();
  ASSERT_EQ(replaced.authorization.owner, OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  EXPECT_EQ(replaced.mailboxGeneration, 1U);
  EXPECT_EQ(replaced.qualificationGeneration, 1U);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager));

  // The production WinSystem invalidation signal is registered by CVideoPlayer
  // and routes through DispatchOutputAuthorityInvalidation to this manager.
  // There is no CURRENT video frame after close from which the ordinary
  // presentation successor path could rebuild an output command.
  winSystem.EmitOutputAuthorityInvalidation(
      CWinSystemBase::OutputAuthorityInvalidation::SURFACE_REPLACEMENT);

  ASSERT_EQ(winSystem.commands.size(), 2U);
  const auto successor = winSystem.commands.back();
  ASSERT_EQ(successor.authorization.owner, OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  EXPECT_GT(successor.mailboxGeneration, replaced.mailboxGeneration);
  EXPECT_GT(successor.qualificationGeneration, replaced.qualificationGeneration);
  EXPECT_EQ(successor.authorization.identity, replaced.authorization.identity);
  EXPECT_EQ(successor.authorization.handle.index, replaced.authorization.handle.index);
  EXPECT_EQ(successor.authorization.handle.generation, replaced.authorization.handle.generation);
  EXPECT_EQ(successor.authorization.rendererGeneration,
            replaced.authorization.rendererGeneration);
  EXPECT_EQ(successor.authorization.displayGeneration, replaced.authorization.displayGeneration);
  EXPECT_EQ(successor.authorization.settingsGeneration,
            replaced.authorization.settingsGeneration);
  EXPECT_TRUE(HasSameQualifiedOutputPolicyContract(successor.policy, replaced.policy));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);

  // The superseded exact transfer cannot report a late success. The fresh
  // command remains the sole completion identity for the requalified output.
  winSystem.idleSdrCompletionHandler(replaced, true);
  EXPECT_EQ(winSystem.completionResult, SystemNeutralOutputCompletionLedgerResult::STALE);
  winSystem.idleSdrCompletionHandler(successor, true);
  EXPECT_EQ(winSystem.completionResult,
            SystemNeutralOutputCompletionLedgerResult::COMPLETED_SUCCESS);
}

// These tests exercise the real Wayland Actor::Protocol enqueue/consume path,
// unlike SynchronousSurfaceReplacementDuringIdleSdrDispatchPreservesSuccessor.
// The queued replacement models the exact timing of an EGL transition returning
// REPLACED_AWAITING_EXACT_SUCCESSOR; no callback is emitted in Submit().
TEST(TestRenderManagerOutputShadow,
     QueuedWaylandSurfaceReplacementReissuesIdleSdrWhilePlayerRegistered)
{
  using namespace KODI::VIDEO;
  CScopedJobManagerRegistration registeredJobManager;
  CQueuedIdleSdrWaylandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  size_t deliveredInvalidations = 0;
  auto observer = winSystem.RegisterOnOutputAuthorityInvalidation(
      [&](const CWinSystemBase::OutputAuthorityInvalidationEvent& event)
      {
        if (event.type == CWinSystemBase::OutputAuthorityInvalidation::SURFACE_REPLACEMENT)
          ++deliveredInvalidations;
      });

  CTestPlayerCallback playerCallback;
  CTestVideoPlayerForIdleCompletion player(playerCallback);
  auto& manager = player.RenderManagerForTest();
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots)
                  .outputEnvironment.HasAuthoritativeGuiFacts());

  ASSERT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  ASSERT_TRUE(winSystem.queuedReplacement);
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_EQ(deliveredInvalidations, 0U); // Submission only queued the event.

  winSystem.DrainQueuedInvalidationsForTest(); // Actual OUTPUT_AUTHORITY_INVALIDATION consumer.

  EXPECT_EQ(deliveredInvalidations, 1U);
  ASSERT_EQ(winSystem.commands.size(), 2U);
  EXPECT_GT(winSystem.commands.back().mailboxGeneration,
            winSystem.commands.front().mailboxGeneration);
  EXPECT_GT(winSystem.commands.back().qualificationGeneration,
            winSystem.commands.front().qualificationGeneration);
}

TEST(TestRenderManagerOutputShadow,
     DistinctQueuedSurfaceReplacementsReconcileByExactEventIdentity)
{
  using namespace KODI::VIDEO;
  CScopedJobManagerRegistration registeredJobManager;
  CQueuedIdleSdrWaylandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  size_t delivered{};
  auto observer = winSystem.RegisterOnOutputAuthorityInvalidation(
      [&](const CWinSystemBase::OutputAuthorityInvalidationEvent& event)
      {
        if (event.type == CWinSystemBase::OutputAuthorityInvalidation::SURFACE_REPLACEMENT)
          ++delivered;
      });
  CTestPlayerCallback playerCallback;
  CTestVideoPlayerForIdleCompletion player(playerCallback);
  auto& manager = player.RenderManagerForTest();
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots)
                  .outputEnvironment.HasAuthoritativeGuiFacts());

  ASSERT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  ASSERT_EQ(winSystem.queuedInvalidationIds.size(), 1U);
  const auto firstEvent = winSystem.queuedInvalidationIds.front();
  ASSERT_NE(firstEvent, 0U);
  const auto firstRetained = winSystem.recovery.Peek();
  ASSERT_TRUE(firstRetained);
  const uint64_t firstSurfaceGeneration =
      winSystem.replacementSurface.GetSnapshot().publicationGeneration;

  // A distinct second replacement is queued before either protocol message is consumed. The
  // first event's acknowledgement must match its identity and leave the second event actionable.
  const auto secondEvent = winSystem.QueueReplacementForTest();
  ASSERT_NE(secondEvent, 0U);
  ASSERT_NE(firstEvent, secondEvent);
  EXPECT_GT(winSystem.replacementSurface.GetSnapshot().publicationGeneration,
            firstSurfaceGeneration);
  EXPECT_EQ(delivered, 0U);
  winSystem.DrainQueuedInvalidationsForTest();

  EXPECT_EQ(delivered, 2U);
  ASSERT_EQ(winSystem.serviceCalls, 1U);
  ASSERT_EQ(winSystem.acceptedSuccessors.size(), 1U);
  EXPECT_GT(winSystem.acceptedSuccessors.front().mailboxGeneration,
            firstRetained->command.mailboxGeneration);
  EXPECT_GT(winSystem.acceptedSuccessors.front().qualificationGeneration,
            firstRetained->command.qualificationGeneration);
  EXPECT_EQ(winSystem.maximumDispatchDepth, 1U);
}

TEST(TestRenderManagerOutputShadow,
     PendingWithoutQueuedReplacementCannotSuppressLaterSurfaceReplacement)
{
  using namespace KODI::VIDEO;
  CScopedJobManagerRegistration registeredJobManager;
  CQueuedIdleSdrWaylandWinSystem winSystem;
  winSystem.queueOriginInvalidation = false;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  size_t delivered{};
  auto observer = winSystem.RegisterOnOutputAuthorityInvalidation(
      [&](const CWinSystemBase::OutputAuthorityInvalidationEvent& event)
      {
        if (event.type == CWinSystemBase::OutputAuthorityInvalidation::SURFACE_REPLACEMENT)
          ++delivered;
      });
  CTestPlayerCallback playerCallback;
  CTestVideoPlayerForIdleCompletion player(playerCallback);
  auto& manager = player.RenderManagerForTest();
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots)
                  .outputEnvironment.HasAuthoritativeGuiFacts());

  ASSERT_TRUE(manager.RequestCanonicalIdleSdrSuccessor()); // PENDING, but queue is empty.
  EXPECT_TRUE(winSystem.queuedInvalidationIds.empty());
  EXPECT_FALSE(winSystem.recovery.Peek());

  const auto unrelatedReplacement = winSystem.QueueReplacementForTest();
  ASSERT_NE(unrelatedReplacement, 0U);
  winSystem.DrainQueuedInvalidationsForTest();

  EXPECT_EQ(delivered, 1U);
  ASSERT_EQ(winSystem.serviceCalls, 1U);
  ASSERT_EQ(winSystem.acceptedSuccessors.size(), 1U);
  EXPECT_EQ(winSystem.maximumDispatchDepth, 1U);
}

TEST(TestRenderManagerOutputShadow,
     QueuedWaylandSurfaceReplacementAfterPlayerTeardownRequiresSurvivingIdleSdrSuccessor)
{
  using namespace KODI::VIDEO;
  CScopedJobManagerRegistration registeredJobManager;
  CQueuedIdleSdrWaylandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  auto completionLedger = std::make_shared<SystemNeutralOutputCompletionLedger>();
  winSystem.SetSystemNeutralOutputCompletionLedger(completionLedger);
  size_t deliveredInvalidations = 0;
  auto observer = winSystem.RegisterOnOutputAuthorityInvalidation(
      [&](const CWinSystemBase::OutputAuthorityInvalidationEvent& event)
      {
        if (event.type == CWinSystemBase::OutputAuthorityInvalidation::SURFACE_REPLACEMENT)
          ++deliveredInvalidations;
      });

  CTestPlayerCallback playerCallback;
  auto player = std::make_unique<CTestVideoPlayerForIdleCompletion>(playerCallback);
  auto& manager = player->RenderManagerForTest();
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots)
                  .outputEnvironment.HasAuthoritativeGuiFacts());

  ASSERT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  ASSERT_TRUE(winSystem.queuedReplacement);
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_EQ(deliveredInvalidations, 0U);

  const auto retainedBeforeTeardown = winSystem.recovery.Peek();
  ASSERT_TRUE(retainedBeforeTeardown)
      << "the producer must transfer the exact successor before its owner is destroyed";
  const auto first = winSystem.commands.front();
  const auto retainedCommand = retainedBeforeTeardown->command;
  EXPECT_GT(retainedCommand.mailboxGeneration, first.mailboxGeneration);
  EXPECT_GT(retainedCommand.qualificationGeneration, first.qualificationGeneration);

  // The real destructor unregisters the player callback before CloseFile completes. The exact
  // successor must already be owned by the surviving platform slot at this point.
  player.reset();
  const auto retainedAfterTeardown = winSystem.recovery.Peek();
  ASSERT_TRUE(retainedAfterTeardown);
  EXPECT_EQ(retainedAfterTeardown->command.mailboxGeneration,
            retainedCommand.mailboxGeneration);
  EXPECT_EQ(retainedAfterTeardown->command.qualificationGeneration,
            retainedCommand.qualificationGeneration);

  winSystem.DrainQueuedInvalidationsForTest();
  ASSERT_EQ(deliveredInvalidations, 1U);

  ASSERT_EQ(winSystem.serviceCalls, 1U);
  ASSERT_EQ(winSystem.acceptedSuccessors.size(), 1U);
  ASSERT_EQ(winSystem.commands.size(), 2U);
  const auto& successor = winSystem.acceptedSuccessors.front();
  EXPECT_EQ(successor.authorization.owner, OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  EXPECT_GT(successor.mailboxGeneration, first.mailboxGeneration);
  EXPECT_GT(successor.qualificationGeneration, first.qualificationGeneration);
  EXPECT_EQ(successor.mailboxGeneration, retainedCommand.mailboxGeneration);
  EXPECT_EQ(successor.qualificationGeneration, retainedCommand.qualificationGeneration);
  EXPECT_EQ(KODI::WINDOWING::WAYLAND::ClassifyQualifiedOutputSurfaceAlreadyCurrent(
                successor, winSystem.replacementSurface.GetSnapshot(),
                *winSystem.replacementLifetime,
                KODI::WINDOWING::WAYLAND::OutputPresentationAdmission::GUI_CONTROL),
            KODI::WINDOWING::WAYLAND::QualifiedOutputSurfaceAlreadyCurrentStatus::ACCEPTED);
  EXPECT_EQ(winSystem.transactionCoordinator.ValidatePendingOutputSuccessor(successor),
            KODI::WINDOWING::WAYLAND::WaylandPendingOutputSuccessorStatus::DUPLICATE);
  EXPECT_EQ(winSystem.transactionCoordinator.ValidatePendingOutputSuccessor(first),
            KODI::WINDOWING::WAYLAND::WaylandPendingOutputSuccessorStatus::STALE);
  EXPECT_EQ(KODI::WINDOWING::WAYLAND::ClassifyQualifiedOutputSurfaceAlreadyCurrent(
                first, winSystem.replacementSurface.GetSnapshot(),
                *winSystem.replacementLifetime,
                KODI::WINDOWING::WAYLAND::OutputPresentationAdmission::GUI_CONTROL),
            KODI::WINDOWING::WAYLAND::QualifiedOutputSurfaceAlreadyCurrentStatus::STALE);
  EXPECT_EQ(winSystem.maximumDispatchDepth, 1U);
  EXPECT_EQ(completionLedger->Complete(first, true),
            SystemNeutralOutputCompletionLedgerResult::STALE);
  EXPECT_EQ(completionLedger->Complete(successor, true),
            SystemNeutralOutputCompletionLedgerResult::COMPLETED_SUCCESS);

  winSystem.DrainQueuedInvalidationsForTest();
  EXPECT_EQ(winSystem.serviceCalls, 2U);
  EXPECT_EQ(winSystem.commands.size(), 2U);
  EXPECT_EQ(winSystem.acceptedSuccessors.size(), 1U);
  EXPECT_EQ(winSystem.maximumDispatchDepth, 1U);
}

TEST(TestRenderManagerOutputShadow,
     SynchronousSurfaceReplacementDuringIdleSdrDispatchPreservesSuccessor)
{
  using namespace KODI::VIDEO;
  CScopedJobManagerRegistration registeredJobManager;
  CRecordingOutputCommandWinSystem winSystem;
  winSystem.deliveryStatus = CurrentOutputAuthorizationCommandDeliveryStatus::PENDING;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  auto ledger = std::make_shared<SystemNeutralOutputCompletionLedger>();
  winSystem.SetSystemNeutralOutputCompletionLedger(ledger);
  CTestPlayerCallback playerCallback;
  CTestVideoPlayerForIdleCompletion player(playerCallback);
  auto& manager = player.RenderManagerForTest();
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance = GuiReferenceWhiteProvenance::USER_POLICY;
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots)
                  .outputEnvironment.HasAuthoritativeGuiFacts());

  bool invalidatedInsideDispatch = false;
  winSystem.onOutputCommandDispatch = [&](const auto& command)
  {
    if (command.authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
        !invalidatedInsideDispatch)
    {
      invalidatedInsideDispatch = true;
      winSystem.EmitOutputAuthorityInvalidation(
          CWinSystemBase::OutputAuthorityInvalidation::SURFACE_REPLACEMENT);
    }
  };
  EXPECT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  ASSERT_TRUE(invalidatedInsideDispatch);
  // PENDING is a transferred obligation rather than failure. The original submit has returned
  // before the fresh generation is handed off, so the callback never nests a platform dispatch.
  ASSERT_EQ(winSystem.commands.size(), 2U);
  EXPECT_GT(winSystem.commands.back().mailboxGeneration,
            winSystem.commands.front().mailboxGeneration);
  EXPECT_GT(winSystem.commands.back().qualificationGeneration,
            winSystem.commands.front().qualificationGeneration);
}

TEST(TestRenderManagerOutputShadow,
     IdleSdrCompletionWorksWithoutImageDescriptionPreparationPlatform)
{
  using namespace KODI::VIDEO;

  CScopedJobManagerRegistration registeredJobManager;

  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  ASSERT_FALSE(winSystem.GetOutputImageDescriptionPreparationPlatform());
  auto completionLedger = std::make_shared<SystemNeutralOutputCompletionLedger>();
  winSystem.SetSystemNeutralOutputCompletionLedger(completionLedger);

  CTestPlayerCallback playerCallback;
  auto player = std::make_unique<CTestVideoPlayerForIdleCompletion>(playerCallback);
  ASSERT_TRUE(winSystem.idleSdrCompletionHandler);

  auto& manager = player->RenderManagerForTest();
  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;
  const auto published = CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);
  ASSERT_TRUE(published.outputEnvironment.HasAuthoritativeGuiFacts());

  ASSERT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  ASSERT_EQ(winSystem.commands.size(), 1U);
  const auto exactIdleCommand = winSystem.commands.front();
  ASSERT_EQ(exactIdleCommand.authorization.owner, OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  ASSERT_TRUE(exactIdleCommand.IsTransportValid());
  const auto stillInstalledCompletionHandler = winSystem.idleSdrCompletionHandler;

  // Repeated CloseFile/UnInit convergence observes the transferred exact command and does not
  // issue a new platform transaction.
  ASSERT_TRUE(manager.RequestCanonicalIdleSdrSuccessor());
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));

  // The platform callback targets the application-scoped ledger, not the player's shadow.
  ASSERT_TRUE(winSystem.idleSdrCompletionHandler);
  EXPECT_EQ(completionLedger->Prepare(exactIdleCommand),
            SystemNeutralOutputCompletionLedgerResult::DUPLICATE);
  winSystem.idleSdrCompletionHandler(exactIdleCommand, true);
  ASSERT_EQ(winSystem.completionResult,
            SystemNeutralOutputCompletionLedgerResult::COMPLETED_SUCCESS);

  // Repeated CloseFile calls after logical commit use the production
  // close-finalized path and remain a no-op for this exact intent.
  player->MarkCloseFinalizedForTest();
  EXPECT_TRUE(player->CloseFile());
  EXPECT_TRUE(player->CloseFile());
  EXPECT_EQ(winSystem.commands.size(), 1U);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));

  // The application-scoped owner remains installed when the player dies. Its exact terminal
  // record rejects a duplicate callback.
  player.reset();
  stillInstalledCompletionHandler(exactIdleCommand, true);
  EXPECT_EQ(winSystem.completionResult, SystemNeutralOutputCompletionLedgerResult::STALE);
}

TEST(TestRenderManagerOutputShadow,
     AcceptedIdleSdrCompletionOwnerSurvivesVideoPlayerDestruction)
{
  using namespace KODI::VIDEO;

  CScopedProcessThreadMessenger registeredProcessThread;
  CScopedJobManagerRegistration registeredJobManager;
  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  ASSERT_FALSE(winSystem.GetOutputImageDescriptionPreparationPlatform());
  auto applicationCompletionLedger = std::make_shared<SystemNeutralOutputCompletionLedger>();
  winSystem.SetSystemNeutralOutputCompletionLedger(applicationCompletionLedger);

  CTestPlayerCallback playerCallback;
  auto player = std::make_unique<CTestVideoPlayerForIdleCompletion>(playerCallback);
  auto& manager = player->RenderManagerForTest();

  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;
  const auto published = CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);
  ASSERT_TRUE(published.outputEnvironment.HasAuthoritativeGuiFacts());

  // Exercise the real CloseFile path: it finalizes renderer teardown, submits
  // the canonical idle request, and returns without waiting for Wayland's
  // owner-task terminal completion.
  ASSERT_TRUE(player->CloseFile());
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);
  const auto exactAcceptedCommand = winSystem.commands.front();
  ASSERT_TRUE(exactAcceptedCommand.IsTransportValid());
  ASSERT_EQ(exactAcceptedCommand.authorization.owner, OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  const auto queuedCompletionTask = winSystem.idleSdrCompletionHandler;
  ASSERT_TRUE(queuedCompletionTask);

  // ClosePlayer's final local shared_ptr destruction runs the repeat-close path; transferred
  // local transport state makes it idempotent without requiring the player's shadow to commit.
  ASSERT_TRUE(player->CloseFile());
  ASSERT_EQ(winSystem.commands.size(), 1U);
  player.reset();

  // The terminal callback is retained by the application/platform bridge and remains valid
  // after CVideoPlayer and its embedded RenderManager die.
  EXPECT_TRUE(winSystem.idleSdrCompletionHandler)
      << "application-scoped exact completion bridge was removed with CVideoPlayer";
  auto mismatchedCommand = exactAcceptedCommand;
  ++mismatchedCommand.qualificationGeneration;
  queuedCompletionTask(mismatchedCommand, true);
  EXPECT_EQ(winSystem.completionResult, SystemNeutralOutputCompletionLedgerResult::STALE);
  queuedCompletionTask(exactAcceptedCommand, true);
  EXPECT_EQ(winSystem.completionResult,
            SystemNeutralOutputCompletionLedgerResult::COMPLETED_SUCCESS);
  queuedCompletionTask(exactAcceptedCommand, true);
  EXPECT_EQ(winSystem.completionResult, SystemNeutralOutputCompletionLedgerResult::STALE);

  SystemNeutralOutputCompletionLedger shutdownLedger;
  ASSERT_EQ(shutdownLedger.Prepare(exactAcceptedCommand),
            SystemNeutralOutputCompletionLedgerResult::PREPARED);
  ASSERT_EQ(shutdownLedger.Accept(exactAcceptedCommand),
            SystemNeutralOutputCompletionLedgerResult::ACCEPTED);
  shutdownLedger.CancelPending();
  EXPECT_EQ(shutdownLedger.Complete(exactAcceptedCommand, true),
            SystemNeutralOutputCompletionLedgerResult::STALE);
  winSystem.SetSystemNeutralOutputCompletionLedger({});
  EXPECT_FALSE(winSystem.idleSdrCompletionHandler);
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     SurfaceReplacementReissuesCurrentAuthorizationForLateInitialProducers)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8802);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  const auto first = CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(first);
  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);

  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  const uint64_t supersededCollectorGeneration =
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager);

  // This models HDR EGL surface recreation after the first logical output
  // command has been accepted but before the surface/render-target producers
  // are complete.  The current frame remains legal; only the physical
  // preparation and output-shadow lifetimes are replaced.
  manager.NotifySurfaceReplacement();

  const auto successor = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(successor);
  ASSERT_EQ(winSystem.commands.size(), 1U);
  EXPECT_EQ(winSystem.commands.front().mailboxGeneration, successor->mailboxGeneration);
  EXPECT_EQ(winSystem.commands.front().qualificationGeneration,
            successor->qualificationGeneration);
  EXPECT_GT(successor->mailboxGeneration, first->mailboxGeneration);
  EXPECT_GT(successor->qualificationGeneration, first->qualificationGeneration);
  EXPECT_EQ(successor->authorization.owner, first->authorization.owner);
  EXPECT_EQ(successor->authorization.identity.epoch, first->authorization.identity.epoch);
  EXPECT_EQ(successor->authorization.identity.sequence, first->authorization.identity.sequence);
  EXPECT_EQ(successor->authorization.identity.timelineGeneration,
            first->authorization.identity.timelineGeneration);
  EXPECT_EQ(successor->authorization.handle, first->authorization.handle);
  EXPECT_EQ(successor->authorization.rendererGeneration,
            first->authorization.rendererGeneration);
  EXPECT_EQ(successor->authorization.displayGeneration, first->authorization.displayGeneration);
  EXPECT_EQ(successor->authorization.settingsGeneration, first->authorization.settingsGeneration);
  ASSERT_TRUE(successor->guiPreparation);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, frame.handle));

  const uint64_t collectorGeneration =
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager);
  EXPECT_GT(collectorGeneration, supersededCollectorGeneration);
  const auto publications = MakeStage4APublications(frame);
  EXPECT_EQ(manager
                .PublishOutputSurfacePreparation(publications.surface,
                                                 supersededCollectorGeneration)
                .status,
            OutputPreparationPublicationStatus::STALE);
  EXPECT_TRUE(platform->commands.empty());
  ASSERT_EQ(manager.PublishOutputSurfacePreparation(publications.surface, collectorGeneration).status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_TRUE(platform->commands.empty());
  ASSERT_EQ(manager.PublishVideoRenderTargetPreparation(publications.target, collectorGeneration)
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);

  // The late facts self-advance the exact successor into the real platform
  // preparation path.  Before the successor reissue this remained empty until
  // a seek happened to publish another current output command.
  ASSERT_EQ(platform->commands.size(), 1U);
  EXPECT_EQ(platform->commands.front().authorization.owner, successor->authorization.owner);
  EXPECT_EQ(platform->commands.front().authorization.identity.epoch,
            successor->authorization.identity.epoch);
  EXPECT_EQ(platform->commands.front().authorization.identity.sequence,
            successor->authorization.identity.sequence);
  EXPECT_EQ(platform->commands.front().authorization.identity.timelineGeneration,
            successor->authorization.identity.timelineGeneration);
  EXPECT_EQ(platform->commands.front().authorization.handle, successor->authorization.handle);
  EXPECT_EQ(platform->commands.front().authorization.rendererGeneration,
            successor->authorization.rendererGeneration);
  EXPECT_EQ(platform->commands.front().authorization.displayGeneration,
            successor->authorization.displayGeneration);
  EXPECT_EQ(platform->commands.front().authorization.settingsGeneration,
            successor->authorization.settingsGeneration);
  EXPECT_EQ(platform->commands.front().outputCommandMailboxGeneration,
            successor->mailboxGeneration);
  EXPECT_EQ(platform->commands.front().collectorQualificationGeneration, collectorGeneration);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     SurfaceSuccessorRecollectsExactProducersWithoutAnotherRenderOpportunity)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  struct RendererReset
  {
    CRenderManager& manager;
    ~RendererReset() { static_cast<void>(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr)); }
  } rendererReset{manager};
  const auto frame = ConfigureStage4ACurrent(manager, 8810);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);

  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);

  const auto publications = MakeStage4APublications(frame);
  OutputSurfacePreparationProducerOwner surfaceOwner;
  GuiCompositePreparationProducerOwner guiOwner;
  VideoRenderTargetPreparationProducerOwner targetOwner;
  ASSERT_EQ(surfaceOwner.BeginPhysicalLifetime(OutputSurfaceEncoding::PQ).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(surfaceOwner
                .PublishAvailable(OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(guiOwner
                .PublishAvailable(GuiCompositeEncoding::SDR_IN_PQ, 203.0F,
                                  OutputColorRange::FULL)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(targetOwner
                .PublishAvailable(publications.target.executionContextGeneration,
                                  publications.target.encoding, publications.target.range.value(),
                                  publications.target.allocationWidth,
                                  publications.target.allocationHeight,
                                  publications.target.format,
                                  publications.target.nativeHlg)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);

  // Establish the failed first intent: the surface and GUI describe PQ, while
  // the initial render-target facts disagree. The physical successor must
  // collect a fresh target snapshot rather than reusing this incoherent tuple.
  ASSERT_EQ(manager.PublishOutputSurfacePreparation(
                publications.surface,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  auto incoherentTarget = publications.target;
  incoherentTarget.encoding = OutputEncoding::SDR_BT709;
  ASSERT_EQ(manager.PublishVideoRenderTargetPreparation(
                incoherentTarget,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(manager.PublishGuiCompositePreparation(
                publications.gui,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);
  const auto obsoletePreparation = platform->commands.front();
  auto wrongMetadata = publications.metadata;
  wrongMetadata.encoding = OutputSurfaceEncoding::SDR;
  ASSERT_EQ(manager.PublishOutputImageDescriptionPreparation(
                wrongMetadata,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

  const uint64_t oldCollector =
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager);
  winSystem.onOutputCommandDispatch = [&](const CurrentOutputAuthorizationCommand& command) {
    if (command.mailboxGeneration <= obsoletePreparation.outputCommandMailboxGeneration)
      return;
    ASSERT_EQ(surfaceOwner.BeginPhysicalLifetime(OutputSurfaceEncoding::PQ).status,
              OutputPreparationProducerPublicationStatus::PUBLISHED);
    ASSERT_EQ(surfaceOwner
                  .PublishAvailable(OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL)
                  .status,
              OutputPreparationProducerPublicationStatus::PUBLISHED);
    winSystem.outputPreparationSurfaceSnapshot = surfaceOwner.GetSnapshot();
    winSystem.outputPreparationGuiSnapshot = guiOwner.GetSnapshot();
  };
  winSystem.outputPreparationSurfaceSnapshot = surfaceOwner.GetSnapshot();
  winSystem.outputPreparationGuiSnapshot = guiOwner.GetSnapshot();
  renderer.outputPreparationTargetSnapshot = targetOwner.GetSnapshot();

  // This is the sole recovery trigger. No additional picture, input event or
  // renderer pass is injected between surface replacement and the new request.
  manager.NotifySurfaceReplacement();
  const auto successor = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(successor);
  ASSERT_GT(successor->mailboxGeneration, obsoletePreparation.outputCommandMailboxGeneration);
  ASSERT_GT(successor->qualificationGeneration,
            obsoletePreparation.transitionGeneration);
  ASSERT_EQ(platform->commands.size(), 2U);
  const auto& exactPreparation = platform->commands.back();
  EXPECT_EQ(exactPreparation.authorization.identity.epoch, frame.identity.epoch);
  EXPECT_EQ(exactPreparation.authorization.identity.sequence, frame.identity.sequence);
  EXPECT_EQ(exactPreparation.authorization.identity.timelineGeneration,
            frame.identity.timelineGeneration);
  EXPECT_EQ(exactPreparation.authorization.handle, frame.handle);
  EXPECT_EQ(exactPreparation.outputCommandMailboxGeneration, successor->mailboxGeneration);
  EXPECT_EQ(exactPreparation.transitionGeneration, successor->qualificationGeneration);
  EXPECT_GT(exactPreparation.collectorQualificationGeneration, oldCollector);

  auto readyMetadata = publications.metadata;
  readyMetadata.preparedResourceGeneration = 8810;
  EXPECT_EQ(manager.CommitOutputImageDescriptionPreparation(
                {OutputImageDescriptionPreparationEventKind::READY, exactPreparation, 8810,
                 OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED},
                readyMetadata)
                .status,
            OutputImageDescriptionPreparationCommitStatus::PUBLISHED);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->target.executionContextGeneration,
            publications.target.executionContextGeneration);
  EXPECT_EQ(accepted->target.encoding, publications.target.encoding);
  EXPECT_EQ(accepted->metadata.preparedResourceGeneration, 8810U);
  const auto currentCommand = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(currentCommand);
  EXPECT_TRUE(currentCommand->preparation.has_value());
  EXPECT_EQ(currentCommand->authorization.identity.sequence, frame.identity.sequence);
  EXPECT_EQ(currentCommand->authorization.handle, frame.handle);
  ASSERT_FALSE(winSystem.commands.empty());
  EXPECT_TRUE(winSystem.commands.back().preparation.has_value());
  EXPECT_EQ(winSystem.commands.back().mailboxGeneration, currentCommand->mailboxGeneration);

  // Completion from the rejected pre-replacement request cannot replace the
  // exact accepted successor contract.
  auto staleMetadata = publications.metadata;
  staleMetadata.preparedResourceGeneration = 8809;
  EXPECT_EQ(manager.CommitOutputImageDescriptionPreparation(
                {OutputImageDescriptionPreparationEventKind::READY, obsoletePreparation, 8809,
                 OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED},
                staleMetadata)
                .status,
            OutputImageDescriptionPreparationCommitStatus::STALE_QUALIFICATION);
  EXPECT_EQ(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager)->metadata
                .preparedResourceGeneration,
            8810U);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     RapidSurfaceReplacementsRejectOlderPreparationAndKeepCurrentSuccessor)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  struct RendererReset
  {
    CRenderManager& manager;
    ~RendererReset() { static_cast<void>(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr)); }
  } rendererReset{manager};
  const auto frame = ConfigureStage4ACurrent(manager, 8811);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);

  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  const auto publications = MakeStage4APublications(frame);
  OutputSurfacePreparationProducerOwner surfaceOwner;
  GuiCompositePreparationProducerOwner guiOwner;
  VideoRenderTargetPreparationProducerOwner targetOwner;
  ASSERT_EQ(surfaceOwner.BeginPhysicalLifetime(OutputSurfaceEncoding::PQ).status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(surfaceOwner
                .PublishAvailable(OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(guiOwner
                .PublishAvailable(GuiCompositeEncoding::SDR_IN_PQ, 203.0F,
                                  OutputColorRange::FULL)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  ASSERT_EQ(targetOwner
                .PublishAvailable(publications.target.executionContextGeneration,
                                  publications.target.encoding, publications.target.range.value(),
                                  publications.target.allocationWidth,
                                  publications.target.allocationHeight,
                                  publications.target.format,
                                  publications.target.nativeHlg)
                .status,
            OutputPreparationProducerPublicationStatus::PUBLISHED);
  winSystem.outputPreparationSurfaceSnapshot = surfaceOwner.GetSnapshot();
  winSystem.outputPreparationGuiSnapshot = guiOwner.GetSnapshot();
  renderer.outputPreparationTargetSnapshot = targetOwner.GetSnapshot();
  winSystem.onOutputCommandDispatch = [&](const CurrentOutputAuthorizationCommand& command) {
    if (command.mailboxGeneration <= 1)
      return;
    ASSERT_EQ(surfaceOwner.BeginPhysicalLifetime(OutputSurfaceEncoding::PQ).status,
              OutputPreparationProducerPublicationStatus::PUBLISHED);
    ASSERT_EQ(surfaceOwner
                  .PublishAvailable(OutputSurfaceEncoding::PQ, 10, OutputColorRange::FULL)
                  .status,
              OutputPreparationProducerPublicationStatus::PUBLISHED);
    winSystem.outputPreparationSurfaceSnapshot = surfaceOwner.GetSnapshot();
  };

  manager.NotifySurfaceReplacement();
  ASSERT_EQ(platform->commands.size(), 1U);
  const auto firstPreparation = platform->commands.back();
  const auto firstSurfaceSuccessor = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(firstSurfaceSuccessor);

  manager.NotifySurfaceReplacement();
  ASSERT_EQ(platform->commands.size(), 2U);
  const auto currentPreparation = platform->commands.back();
  const auto currentSurfaceSuccessor = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(currentSurfaceSuccessor);
  EXPECT_GT(currentSurfaceSuccessor->mailboxGeneration,
            firstSurfaceSuccessor->mailboxGeneration);
  EXPECT_GT(currentPreparation.collectorQualificationGeneration,
            firstPreparation.collectorQualificationGeneration);

  auto staleMetadata = publications.metadata;
  staleMetadata.preparedResourceGeneration = 8811;
  EXPECT_EQ(manager.CommitOutputImageDescriptionPreparation(
                {OutputImageDescriptionPreparationEventKind::READY, firstPreparation, 8811,
                 OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED},
                staleMetadata)
                .status,
            OutputImageDescriptionPreparationCommitStatus::STALE_QUALIFICATION);

  auto readyMetadata = publications.metadata;
  readyMetadata.preparedResourceGeneration = 8812;
  EXPECT_EQ(manager.CommitOutputImageDescriptionPreparation(
                {OutputImageDescriptionPreparationEventKind::READY, currentPreparation, 8812,
                 OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED},
                readyMetadata)
                .status,
            OutputImageDescriptionPreparationCommitStatus::PUBLISHED);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->target.executionContextGeneration,
            publications.target.executionContextGeneration);
  EXPECT_EQ(accepted->target.encoding, publications.target.encoding);
  EXPECT_EQ(accepted->metadata.preparedResourceGeneration, 8812U);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     CancelledCurrentPresentationDoesNotRearmPreparation)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8812);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  CRecordingOutputCommandWinSystem winSystem;
  CScopedWinSystemRegistration registeredWinSystem(&winSystem);
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  CTestRenderManagerFlushAccess::SetPresentationLifecycleLocked(
      manager, PresentationLifecycleState::SHUTDOWN, false);

  manager.NotifySurfaceReplacement();
  manager.NotifySurfaceReplacement();

  EXPECT_TRUE(platform->commands.empty());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputShadow, AdapterPublicationUsesExactRevocationTransaction)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  AuthorizeCurrentOutputForRevocationTest(manager, 705);

  const auto revocation = CTestRenderManagerFlushAccess::PublishOutputPreparationThroughManager(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  ASSERT_TRUE(revocation);
  EXPECT_EQ(revocation->event, Event::OUTPUT_ADAPTER_CHANGE);
  EXPECT_EQ(revocation->scopes,
            Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION |
                Scope::OUTPUT_TRANSITION);
  EXPECT_TRUE(revocation->drainOutputShadowMailbox);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
}

TEST(TestRenderManagerOutputShadow, InvalidRevocationFailsClosedWithoutShadowMutation)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 706, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, frame, 1));
  ASSERT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);

  const auto revocation = CTestRenderManagerFlushAccess::RevokeAuthority(
      manager, {static_cast<Event>(-1), Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW});

  EXPECT_FALSE(revocation);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);
}

TEST(TestRenderManagerOutputShadow, RevocationFanoutHooksRunWithOwnershipLocksAvailable)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  AuthorizeCurrentOutputForRevocationTest(manager, 707);
  bool preparationUnlocked{false};
  bool diagnosticUnlocked{false};

  const auto snapshot = CTestRenderManagerFlushAccess::BeginAuthorityRevocation(
      manager,
      {Event::COLOR_POLICY_CHANGE,
       Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION |
           Scope::POLICY_QUALIFICATION});
  ASSERT_TRUE(snapshot);

  CTestRenderManagerFlushAccess::DrainOutputShadow(
      manager,
      [&]
      {
        preparationUnlocked =
            CTestRenderManagerFlushAccess::
                StatePresentationAndShadowLocksAreAvailable(manager);
      },
      [&]
      {
        diagnosticUnlocked =
            CTestRenderManagerFlushAccess::
                StatePresentationAndShadowLocksAreAvailable(manager);
      });
  CTestRenderManagerFlushAccess::ExecuteAuthorityRevocation(manager, *snapshot);

  EXPECT_TRUE(preparationUnlocked);
  EXPECT_TRUE(diagnosticUnlocked);
}

TEST(TestRenderManagerOutputShadow, PolicyRevocationRejectsPreparationCopiedOutsideLocks)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 708, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, frame, 1));

  std::promise<void> preparationEntered;
  std::promise<void> releasePreparation;
  auto releaseFuture = releasePreparation.get_future().share();
  std::thread drain(
      [&]
      {
        CTestRenderManagerFlushAccess::DrainOutputShadow(
            manager,
            [&]
            {
              preparationEntered.set_value();
              releaseFuture.wait();
            });
      });
  preparationEntered.get_future().wait();

  auto candidate = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  candidate.settings.rendererPreference =
      candidate.settings.rendererPreference == KODI::VIDEO::RendererPreference::AUTO
          ? KODI::VIDEO::RendererPreference::DIRECT
          : KODI::VIDEO::RendererPreference::AUTO;
  const auto publication =
      CTestRenderManagerFlushAccess::PublishColorSnapshotsThroughManager(manager, candidate);
  ASSERT_TRUE(publication.revocation);

  releasePreparation.set_value();
  drain.join();
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
}

TEST(TestRenderManagerOutputShadow, FailedPromotionProducesNoShadowIntent)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 321, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot);
  auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  ASSERT_TRUE(decision.selected);
  ++decision.selected->handle.generation;
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleHandle());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
}

TEST(TestRenderManagerOutputShadow, ResetInvalidatesShadowIntentWithoutCreatingResources)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 331, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot);
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  ASSERT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowPending(manager));

  manager.ResetPresentation();
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
}

TEST(TestRenderManagerOutputShadow, FlushTimelineAndReplacementInvalidateUndrainedCommands)
{
  for (const auto reason : {RenderFlushReason::TIMELINE_INVALIDATION,
                            RenderFlushReason::RECONFIGURE, RenderFlushReason::SHUTDOWN})
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
    CTestRenderManagerFlushAccess::SetOutputPreparation(
        manager, CTestRenderManagerFlushAccess::OutputPreparation());
    const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
        1, 341, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
        CRenderManager::PresentationRequestType::NORMAL,
        CTestRenderManagerFlushAccess::SourceState(),
        AuthoritativeOutputPolicy(manager));
    CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
    ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));

    CTestRenderManagerFlushAccess::Apply(manager, RenderFlushRequest{reason}, {});
    CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
  }
}

TEST(TestRenderManagerOutputShadow,
     EquivalentFrameReplacementRetainsStablePhysicalOutputAuthorization)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto policy = AuthoritativeOutputPolicy(manager);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 351, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      policy);
  CTestRenderManagerFlushAccess::SetQueued(manager, first);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot);
  auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  ASSERT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());

  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      2, 352, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      policy);
  CTestRenderManagerFlushAccess::SetQueued(manager, second);
  snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot);
  decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  const auto replacement = CTestRenderManagerFlushAccess::ApplyValidatedSchedulerDecision(
      manager, *snapshot, decision);
  ASSERT_EQ(replacement.result, CTestRenderManagerFlushAccess::Applied());
  EXPECT_FALSE(replacement.revocation);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::ShadowAuthorization(manager)->handle, first.handle);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowHasActive(manager));
}

TEST(TestRenderManagerOutputShadow,
     TargetLocalRevocationClassifiesEmptyExactAndRepeatedAuthority)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{
      Event::TIMELINE_INVALIDATION,
      Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
          Scope::PLATFORM_PREPARATION};

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const uint64_t emptyGeneration =
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager);
  const auto empty =
      CTestRenderManagerFlushAccess::RevokeOutputShadow(
          manager, request, emptyGeneration);
  EXPECT_EQ(
      empty.target,
      KODI::VIDEO::VideoAuthorityRevocationTarget::OUTPUT_SHADOW_AUTHORIZATION);
  EXPECT_EQ(empty.outcome, Outcome::NO_OBLIGATION);
  EXPECT_FALSE(empty.cleanup);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager),
      emptyGeneration);

  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 6101, 0.0, FS_NONE,
      CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
          manager, frame, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));

  const uint64_t exactGeneration =
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager);
  const auto revoked =
      CTestRenderManagerFlushAccess::RevokeOutputShadow(
          manager, request, exactGeneration);

  EXPECT_EQ(revoked.outcome, Outcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_EQ(
      revoked.obligation,
      KODI::VIDEO::VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
  EXPECT_FALSE(revoked.cleanup);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager),
      exactGeneration + 1);

  const auto repeated =
      CTestRenderManagerFlushAccess::RevokeOutputShadow(
          manager, request, exactGeneration);
  EXPECT_EQ(repeated.outcome, Outcome::NO_OBLIGATION);
  EXPECT_FALSE(repeated.cleanup);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager),
      exactGeneration + 1);
}

TEST(TestRenderManagerOutputShadow,
     StaleTargetLocalRevocationPreservesNewerAuthorization)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{
      Event::NEWER_OUTPUT_AUTHORIZATION,
      Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
          Scope::OUTPUT_TRANSITION};

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 6201, 0.0, FS_NONE,
      CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));

  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      2, 6202, 0.0, FS_NONE,
      CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
          manager, first, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);

  const uint64_t oldGeneration =
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager);

  ASSERT_EQ(
      CTestRenderManagerFlushAccess::RevokeOutputShadow(
          manager, request, oldGeneration)
          .outcome,
      Outcome::LOGICAL_AUTHORITY_REVOKED);

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
          manager, second, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);

  const uint64_t newerGeneration =
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager);
  ASSERT_GT(newerGeneration, oldGeneration);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::ShadowAuthorization(manager)->handle,
      second.handle);

  const auto stale =
      CTestRenderManagerFlushAccess::RevokeOutputShadow(
          manager, request, oldGeneration);

  EXPECT_EQ(stale.outcome, Outcome::NO_OBLIGATION);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager),
      newerGeneration);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::ShadowAuthorization(manager)->handle,
      second.handle);
}

TEST(TestRenderManagerOutputShadow,
     TargetLocalRevocationCoversEveryMappedEvent)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  using Target = KODI::VIDEO::VideoAuthorityRevocationTarget;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;

  const Scope allLogicalScopes =
      Scope::PRESENTATION | Scope::ADMISSION | Scope::CURRENT_OUTPUT |
      Scope::OUTPUT_SHADOW | Scope::POLICY_QUALIFICATION |
      Scope::OUTPUT_TRANSITION | Scope::PLATFORM_PREPARATION;

  uint64_t sequence{20000};

  for (const Event event :
       KODI::VIDEO::GetVideoAuthorityRevocationEvents())
  {
    SCOPED_TRACE(KODI::VIDEO::ToString(event));

    const auto* rules =
        KODI::VIDEO::GetVideoAuthorityRevocationTargetRules(event);
    ASSERT_NE(rules, nullptr);

    bool outputShadowMapped{false};
    for (const auto& rule : *rules)
    {
      if (rule.target == Target::OUTPUT_SHADOW_AUTHORIZATION)
      {
        outputShadowMapped = true;
        EXPECT_EQ(
            rule.applicability,
            KODI::VIDEO::VideoAuthorityTargetApplicability::REQUIRED);
        EXPECT_EQ(
            rule.binding,
            KODI::VIDEO::VideoAuthorityTargetBindingRequirement::
                CURRENTLY_REQUIRED);
        EXPECT_FALSE(rule.physicalCleanupMayRemainPending);
      }
    }
    ASSERT_TRUE(outputShadowMapped);

    const KODI::VIDEO::VideoAuthorityRevocationRequest request{
        event, allLogicalScopes};
    ASSERT_EQ(
        KODI::VIDEO::ValidateVideoAuthorityRevocationRequest(request),
        KODI::VIDEO::VideoAuthorityRevocationValidationStatus::VALID);

    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
    CTestRenderManagerFlushAccess::SetOutputPreparation(
        manager, CTestRenderManagerFlushAccess::OutputPreparation());

    const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
        1, sequence++, 0.0, FS_NONE,
        CTestRenderManagerFlushAccess::BobMethod(),
        CRenderManager::PresentationRequestType::NORMAL,
        CTestRenderManagerFlushAccess::SourceState(),
        AuthoritativeOutputPolicy(manager));

    ASSERT_TRUE(
        CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
            manager, frame, 1));
    ASSERT_EQ(
        CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);

    const uint64_t generation =
        CTestRenderManagerFlushAccess::
            OutputShadowQualificationGeneration(manager);

    const auto result =
        CTestRenderManagerFlushAccess::RevokeOutputShadow(
            manager, request, generation);

    EXPECT_EQ(result.target, Target::OUTPUT_SHADOW_AUTHORIZATION);
    EXPECT_EQ(result.outcome, Outcome::LOGICAL_AUTHORITY_REVOKED);
    EXPECT_EQ(
        result.obligation,
        KODI::VIDEO::VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);
    EXPECT_EQ(
        result.failureReason,
        KODI::VIDEO::VideoAuthorityTargetFailureReason::NONE);
    EXPECT_FALSE(result.cleanup);
    EXPECT_EQ(
        CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
    EXPECT_FALSE(
        CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  }
}

TEST(TestRenderManagerOutputShadow,
     TargetLocalGenerationExhaustionFailsClosed)
{
  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;
  using Failure = KODI::VIDEO::VideoAuthorityTargetFailureReason;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 21000, 0.0, FS_NONE,
      CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));

  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
          manager, frame, 1));
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);

  const uint64_t exhausted = std::numeric_limits<uint64_t>::max();
  CTestRenderManagerFlushAccess::SetOutputShadowGenerations(
      manager, exhausted - 1, exhausted);

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{
      Event::TIMELINE_INVALIDATION,
      Scope::PRESENTATION | Scope::CURRENT_OUTPUT | Scope::OUTPUT_SHADOW |
          Scope::PLATFORM_PREPARATION};

  const auto result =
      CTestRenderManagerFlushAccess::RevokeOutputShadow(
          manager, request, exhausted);

  EXPECT_EQ(result.target,
            KODI::VIDEO::VideoAuthorityRevocationTarget::
                OUTPUT_SHADOW_AUTHORIZATION);
  EXPECT_EQ(result.outcome, Outcome::FAILED);
  EXPECT_EQ(
      result.obligation,
      KODI::VIDEO::VideoAuthorityTargetObligation::NONE);
  EXPECT_EQ(result.failureReason, Failure::LOGICAL_MUTATION_FAILED);
  EXPECT_FALSE(result.cleanup);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(
          manager),
      exhausted);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);
  EXPECT_NE(
      CTestRenderManagerFlushAccess::OutputShadowDeferredDiagnostics(manager),
      0U);
}

TEST(TestRenderManagerOutputShadow, InvalidationDuringPreparationRejectsCopiedCommand)
{
  using Outcome = KODI::VIDEO::VideoAuthorityTargetOutcome;
  using Obligation = KODI::VIDEO::VideoAuthorityTargetObligation;

  for (int iteration = 0; iteration < 100; ++iteration)
  {
    SCOPED_TRACE(iteration);

    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
    CTestRenderManagerFlushAccess::SetOutputPreparation(
        manager, CTestRenderManagerFlushAccess::OutputPreparation());

    const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
        1, static_cast<uint64_t>(471 + iteration), 0.0, FS_NONE,
        CTestRenderManagerFlushAccess::BobMethod(),
        CRenderManager::PresentationRequestType::NORMAL,
        CTestRenderManagerFlushAccess::SourceState(),
        AuthoritativeOutputPolicy(manager));

    ASSERT_TRUE(
        CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
            manager, frame, 1));

    bool invalidated{false};
    std::optional<KODI::VIDEO::VideoAuthorityTargetResult> revocation;

    CTestRenderManagerFlushAccess::DrainOutputShadow(
        manager,
        [&]
        {
          if (!invalidated)
          {
            invalidated = true;
            revocation =
                CTestRenderManagerFlushAccess::InvalidateOutputShadow(manager);
          }
        });

    ASSERT_TRUE(invalidated);
    ASSERT_TRUE(revocation);
    EXPECT_EQ(revocation->target,
              KODI::VIDEO::VideoAuthorityRevocationTarget::
                  OUTPUT_SHADOW_AUTHORIZATION);
    EXPECT_EQ(revocation->outcome, Outcome::LOGICAL_AUTHORITY_REVOKED);
    EXPECT_EQ(revocation->obligation, Obligation::LOGICAL_AUTHORITY);
    EXPECT_EQ(revocation->failureReason,
              KODI::VIDEO::VideoAuthorityTargetFailureReason::NONE);
    EXPECT_FALSE(revocation->cleanup);

    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
    EXPECT_EQ(
        CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
  }
}

TEST(TestRenderManagerOutputShadow, NewerCommandDuringPreparationSupersedesCopiedCommand)
{
  for (int iteration = 0; iteration < 100; ++iteration)
  {
    SCOPED_TRACE(iteration);

    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
    CTestRenderManagerFlushAccess::SetOutputPreparation(
        manager, CTestRenderManagerFlushAccess::OutputPreparation());

    const auto policy = AuthoritativeOutputPolicy(manager);
    const uint64_t firstSequence =
        static_cast<uint64_t>(10000 + iteration * 2);
    const uint64_t secondSequence = firstSequence + 1;

    const auto first = CTestRenderManagerFlushAccess::MakeFrame(
        1, firstSequence, 0.0, FS_NONE,
        CTestRenderManagerFlushAccess::BobMethod(),
        CRenderManager::PresentationRequestType::NORMAL,
        CTestRenderManagerFlushAccess::SourceState(), policy);

    const auto second = CTestRenderManagerFlushAccess::MakeFrame(
        2, secondSequence, 0.0, FS_NONE,
        CTestRenderManagerFlushAccess::BobMethod(),
        CRenderManager::PresentationRequestType::NORMAL,
        CTestRenderManagerFlushAccess::SourceState(), policy);

    ASSERT_TRUE(
        CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
            manager, first, 1));

    bool superseded{false};
    CTestRenderManagerFlushAccess::DrainOutputShadow(
        manager,
        [&]
        {
          if (!superseded)
          {
            superseded = true;
            ASSERT_TRUE(
                CTestRenderManagerFlushAccess::
                    SetCurrentAndPublishOutputAuthorization(
                        manager, second, 1));
          }
        });

    ASSERT_TRUE(superseded);
    ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
    EXPECT_EQ(
        CTestRenderManagerFlushAccess::ShadowAuthorization(manager)->handle,
        second.handle);
    EXPECT_EQ(
        CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
  }
}

TEST(TestRenderManagerOutputShadow, CommitCompletesBeforeLaterInvalidationClearsIntent)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 491, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, frame, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowPending(manager));

  CTestRenderManagerFlushAccess::InvalidateOutputShadow(manager);
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
}

TEST(TestRenderManagerOutputShadow, PreparationAndDiagnosticsRunWithBothLocksAvailable)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 501, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, frame, 1));
  bool preparationUnlocked{false};
  bool diagnosticUnlocked{false};
  CTestRenderManagerFlushAccess::DrainOutputShadow(
      manager,
      [&]
      {
        preparationUnlocked =
            CTestRenderManagerFlushAccess::PresentationAndShadowLocksAreAvailable(manager);
      },
      [&]
      {
        diagnosticUnlocked =
            CTestRenderManagerFlushAccess::PresentationAndShadowLocksAreAvailable(manager);
      });
  EXPECT_TRUE(preparationUnlocked);
  EXPECT_TRUE(diagnosticUnlocked);
}

TEST(TestRenderManagerOutputShadow, PublicationCompletesWhilePreparationIsBlockedUnlocked)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto policy = AuthoritativeOutputPolicy(manager);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 521, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      policy);
  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      2, 522, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      policy);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, first, 1));

  std::promise<void> preparationEntered;
  std::promise<void> releasePreparation;
  auto releaseFuture = releasePreparation.get_future().share();
  bool blockOnce{true};
  std::thread drain(
      [&]
      {
        CTestRenderManagerFlushAccess::DrainOutputShadow(manager,
                                                         [&]
                                                         {
                                                           if (blockOnce)
                                                           {
                                                             blockOnce = false;
                                                             preparationEntered.set_value();
                                                             releaseFuture.wait();
                                                           }
                                                         });
      });
  preparationEntered.get_future().wait();
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, second, 1));
  releasePreparation.set_value();
  drain.join();

  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::ShadowAuthorization(manager)->handle, second.handle);
}

TEST(TestRenderManagerOutputShadow, InvalidationCompletesWhileDiagnosticsAreBlockedUnlocked)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 531, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, frame, 1));

  std::promise<void> diagnosticEntered;
  std::promise<void> releaseDiagnostic;
  auto releaseFuture = releaseDiagnostic.get_future().share();
  bool blockOnce{true};
  std::thread drain(
      [&]
      {
        CTestRenderManagerFlushAccess::DrainOutputShadow(manager, {},
                                                         [&]
                                                         {
                                                           if (blockOnce)
                                                           {
                                                             blockOnce = false;
                                                             diagnosticEntered.set_value();
                                                             releaseFuture.wait();
                                                           }
                                                         });
      });
  diagnosticEntered.get_future().wait();
  CTestRenderManagerFlushAccess::InvalidateOutputShadow(manager);
  releaseDiagnostic.set_value();
  drain.join();

  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
}

TEST(TestRenderManagerOutputShadow, GenerationExhaustionPropagatesWithoutLosingState)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 511, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL, CTestRenderManagerFlushAccess::SourceState(),
      AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, frame, 1));

  CTestRenderManagerFlushAccess::SetOutputShadowGenerations(manager, 1,
                                                            std::numeric_limits<uint64_t>::max());
  CTestRenderManagerFlushAccess::SetOutputShadowObservationGeneration(
      manager, std::numeric_limits<uint64_t>::max());
  CTestRenderManagerFlushAccess::InvalidateOutputShadow(manager);
  EXPECT_NE(CTestRenderManagerFlushAccess::OutputShadowDeferredDiagnostics(manager), 0U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowDeferredDiagnostics(manager), 0U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);

  CTestRenderManagerFlushAccess::SetOutputShadowGenerations(
      manager, std::numeric_limits<uint64_t>::max(), std::numeric_limits<uint64_t>::max());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  EXPECT_NE(CTestRenderManagerFlushAccess::OutputShadowDeferredDiagnostics(manager), 0U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 1U);
}

TEST(TestRenderManagerOutputShadow, ShutdownDrainTerminatesBeforeManagerDestruction)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  {
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
    CTestRenderManagerFlushAccess::SetOutputPreparation(
        manager, CTestRenderManagerFlushAccess::OutputPreparation());
    const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
        1, 541, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
        CRenderManager::PresentationRequestType::NORMAL,
        CTestRenderManagerFlushAccess::SourceState(),
        AuthoritativeOutputPolicy(manager));
    CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
    ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
    CTestRenderManagerFlushAccess::Apply(manager, RenderFlushRequest{RenderFlushReason::SHUTDOWN},
                                         {});
    CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
    EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);
    EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowPending(manager));
  }
  SUCCEED();
}

TEST(TestRenderManagerPlaybackPolicy, FrameAdvanceIntentLivesUntilSuccessfulApplication)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 135, 1000.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::FRAME_ADVANCE);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->playback.mode, KODI::VIDEO::PresentationPlaybackMode::FRAME_ADVANCE);
  auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  ASSERT_TRUE(decision.selected.has_value());
  decision.selected->handle.generation++;
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleHandle());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, frame.handle));

  decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StalePresentationState());
}

TEST(TestRenderManagerPlaybackPolicy, ForcedPresentationIsConsumedAfterApplication)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::SetQueued(
      manager, CTestRenderManagerFlushAccess::MakeFrame(1, 136, 1000.0));
  CTestRenderManagerFlushAccess::SetForceNext(manager, true);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->playback.mode, KODI::VIDEO::PresentationPlaybackMode::FORCED_PRESENTATION);
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  EXPECT_EQ(decision.type, KODI::VIDEO::PresentationDecisionType::PRESENT);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ForceNext(manager));
}

TEST(TestRenderManagerPlaybackPolicy, SpeedChangeInvalidatesPriorIntentSnapshot)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::SetQueued(manager,
                                           CTestRenderManagerFlushAccess::MakeFrame(1, 137));
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  clock.SetSpeed(DVD_PLAYSPEED_NORMAL * 2);
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleTiming());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, snapshot->queue.front().handle));
}

TEST(TestRenderManagerPlaybackPolicy, RetiredIntentCannotTransferAcrossSlotReuse)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  clock.Pause(true);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto oldFrame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 138, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::FRAME_ADVANCE);
  CTestRenderManagerFlushAccess::SetQueued(manager, oldFrame);

  manager.ResetPresentation();
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, oldFrame.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::Request(manager, oldFrame.handle),
            CRenderManager::PresentationRequestType::FRAME_ADVANCE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, oldFrame));

  const auto newFrame = CTestRenderManagerFlushAccess::MakeFrame(1, 139);
  CTestRenderManagerFlushAccess::SetQueued(manager, newFrame);
  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot->playback.mode, KODI::VIDEO::PresentationPlaybackMode::PAUSED_HOLD);
  EXPECT_EQ(snapshot->queue.front().oneShotIntent, KODI::VIDEO::PresentationOneShotIntent::NONE);
}

TEST(TestRenderManagerSchedulerBoundary, NearDueInterlacedProgressionRetainsCurrentAsPast)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(
      1, 141, -40.0, FS_TOP, CTestRenderManagerFlushAccess::BobMethod());
  const auto next = CTestRenderManagerFlushAccess::MakeFrame(
      2, 142, 20.0, FS_BOT, CTestRenderManagerFlushAccess::BlendMethod());
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetQueued(manager, next);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager, 40.0);
  ASSERT_TRUE(snapshot.has_value());

  KODI::VIDEO::PresentationDecision decision;
  decision.type = KODI::VIDEO::PresentationDecisionType::PRESENT;
  decision.reason = KODI::VIDEO::PresentationDecisionReason::NEAR_DUE;
  decision.selected = snapshot->queue.front();
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  EXPECT_EQ(CTestRenderManagerFlushAccess::Current(manager).presentField, FS_BOT);
  EXPECT_EQ(CTestRenderManagerFlushAccess::Past(manager).handle, current.handle);
}

TEST(TestRenderManagerSchedulerBoundary, ExactWorkOutputDispositionTracksNearDueRetention)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  VideoColorPolicyResult policy;
  policy.rendererGeneration = 1;
  policy.displayGeneration = 1;
  policy.settingsGeneration = 1;

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 141, -40.0, FS_TOP,
                                                           CTestRenderManagerFlushAccess::BobMethod(),
                                                           CRenderManager::PresentationRequestType::NORMAL,
                                                           CTestRenderManagerFlushAccess::SourceState(),
                                                           policy);
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  current.sourceScanState = sourceScan;
  current.executionScanState = MakeVideoExecutionScanStateFromSource(sourceScan);
  current.sourceTemporalState = MakeVideoSourceTemporalState(25, 1, false, false, 0);
  current.fieldRequirement = MakeVideoFieldProcessingRequirement(
      sourceScan, current.executionScanState, current.sourceTemporalState,
      VideoScanDeinterlaceIntent::RENDER_BOB, current.identity, 0.0);
  const auto currentTicket =
      CTestRenderManagerFlushAccess::AttachIssueTicket(manager, current, 1);
  current.presentationEligibility = VideoPresentationEligibilityState::ELIGIBLE;
  current.presentationEligibilityReason = VideoPresentationEligibilityReason::SCHEDULER_CURRENT;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetBobFieldPresentStep(manager, 0);

  auto next = CTestRenderManagerFlushAccess::MakeFrame(2, 142, 10.0, FS_BOT,
                                                        CTestRenderManagerFlushAccess::BlendMethod(),
                                                        CRenderManager::PresentationRequestType::NORMAL,
                                                        CTestRenderManagerFlushAccess::SourceState(),
                                                        policy);
  const auto nextTicket = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, next, 2);
  CTestRenderManagerFlushAccess::SetQueued(manager, next);

  const auto currentOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(
      currentTicket, 1, static_cast<uint64_t>(current.handle.index),
      MakeVideoFieldOutputOperationIdentity(current.fieldRequirement, current.identity,
                                            currentTicket.rendererExecutionGeneration,
                                            currentTicket.runtimeGeneration, 0));
  ASSERT_EQ(manager.GetVideoPresentationOutputDisposition(currentTicket, currentOutput).state,
            VideoPresentationEligibilityState::ELIGIBLE);

  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager, 40.0);
  ASSERT_TRUE(snapshot);
  const auto decision = EvaluatePresentation(*snapshot);
  ASSERT_EQ(decision.type, PresentationDecisionType::PRESENT);
  ASSERT_EQ(decision.reason, PresentationDecisionReason::NEAR_DUE);
  ASSERT_EQ(decision.selected->identity, next.identity);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());

  EXPECT_EQ(CTestRenderManagerFlushAccess::Past(manager).handle, current.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::Current(manager).handle, next.handle);
  const auto retained = manager.GetVideoPresentationOutputDisposition(currentTicket, currentOutput);
  EXPECT_EQ(retained.state, VideoPresentationEligibilityState::ELIGIBLE);
  EXPECT_EQ(retained.reason, VideoPresentationEligibilityReason::SCHEDULER_RETAINED_NEAR_DUE);
  const auto selected = manager.GetVideoPresentationOutputDisposition(
      nextTicket, CTestRenderManagerFlushAccess::ExactIssueOutput(nextTicket, 2,
                                                                  static_cast<uint64_t>(next.handle.index)));
  EXPECT_EQ(selected.state, VideoPresentationEligibilityState::ELIGIBLE);
  EXPECT_EQ(selected.reason, VideoPresentationEligibilityReason::SCHEDULER_CURRENT);

  auto staleTargetBinding = currentOutput;
  ++staleTargetBinding.workTicketIdentity.value;
  const auto mismatch =
      manager.GetVideoPresentationOutputDisposition(currentTicket, staleTargetBinding);
  EXPECT_EQ(mismatch.state, VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE);
  EXPECT_EQ(mismatch.reason, VideoPresentationEligibilityReason::OUTPUT_MISMATCH);

  clock.SetTimelineGeneration(2);
  const auto revoked = manager.GetVideoPresentationOutputDisposition(currentTicket, currentOutput);
  EXPECT_EQ(revoked.state, VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE);
  EXPECT_EQ(revoked.reason, VideoPresentationEligibilityReason::TIMELINE_INVALIDATED);
}

TEST(TestRenderManagerSchedulerBoundary, BobOutputAuthorityTracksSelectedFieldOperation)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 143, 0.0, FS_TOP, CTestRenderManagerFlushAccess::BobMethod());
  const auto sourceScan = MakeVideoSourceScanStateFromFrame(true, true);
  frame.sourceScanState = sourceScan;
  frame.executionScanState = MakeVideoExecutionScanStateFromSource(sourceScan);
  frame.sourceTemporalState = MakeVideoSourceTemporalState(25, 1, false, false, 0);
  frame.fieldRequirement = MakeVideoFieldProcessingRequirement(
      frame.sourceScanState, frame.executionScanState, frame.sourceTemporalState,
      VideoScanDeinterlaceIntent::RENDER_BOB, frame.identity, 0.0);
  ASSERT_TRUE(frame.fieldRequirement.IsStructurallyValidFor(
      frame.identity, SourceScanMode::INTERLACED));

  const auto ticket = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, frame, 1);
  ASSERT_TRUE(ticket.IsValid());
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  const auto field0 = MakeVideoFieldOutputOperationIdentity(
      frame.fieldRequirement, frame.identity, ticket.rendererExecutionGeneration,
      ticket.runtimeGeneration, 0);
  const auto field1 = MakeVideoFieldOutputOperationIdentity(
      frame.fieldRequirement, frame.identity, ticket.rendererExecutionGeneration,
      ticket.runtimeGeneration, 1);
  ASSERT_TRUE(field0);
  ASSERT_TRUE(field1);

  CTestRenderManagerFlushAccess::SetBobFieldPresentStep(manager, 0);
  const auto firstSelection = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(firstSelection.selectedFieldSample);
  EXPECT_EQ(firstSelection.selectedFieldSample->identity.ordinal, 0);
  const auto firstOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(
      ticket, 1, static_cast<uint64_t>(frame.handle.index), field0);
  const auto wrongFirstOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(
      ticket, 2, static_cast<uint64_t>(frame.handle.index), field1);
  EXPECT_EQ(manager.GetVideoPresentationOutputDisposition(ticket, firstOutput).state,
            VideoPresentationEligibilityState::ELIGIBLE);
  EXPECT_EQ(manager.GetVideoPresentationOutputDisposition(ticket, wrongFirstOutput).reason,
            VideoPresentationEligibilityReason::OUTPUT_MISMATCH);

  CTestRenderManagerFlushAccess::SetBobFieldPresentStep(manager, 1);
  const auto secondSelection = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(secondSelection.selectedFieldSample);
  EXPECT_EQ(secondSelection.selectedFieldSample->identity.ordinal, 1);
  const auto secondOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(
      ticket, 3, static_cast<uint64_t>(frame.handle.index), field1);
  const auto wrongSecondOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(
      ticket, 4, static_cast<uint64_t>(frame.handle.index), field0);
  EXPECT_EQ(manager.GetVideoPresentationOutputDisposition(ticket, secondOutput).state,
            VideoPresentationEligibilityState::ELIGIBLE);
  EXPECT_EQ(manager.GetVideoPresentationOutputDisposition(ticket, wrongSecondOutput).reason,
            VideoPresentationEligibilityReason::OUTPUT_MISMATCH);

  const auto permit = manager.ReserveVideoPresentationPermit(ticket, secondOutput, 4501);
  ASSERT_TRUE(permit) << "the exact second-field output may obtain the existing permit";
  EXPECT_EQ(permit->output.fieldOutputOperation, field1);
  EXPECT_FALSE(manager.ReserveVideoPresentationPermit(ticket, wrongSecondOutput, 4502));
}

TEST(TestRenderManagerSchedulerBoundary, ExactWorkOutputDispositionRejectsSchedulerDroppedFrame)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  VideoColorPolicyResult policy;
  policy.rendererGeneration = 1;
  policy.displayGeneration = 1;
  policy.settingsGeneration = 1;

  auto current = CTestRenderManagerFlushAccess::MakeFrame(1, 151, -160.0,
      FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  const auto currentTicket =
      CTestRenderManagerFlushAccess::AttachIssueTicket(manager, current, 1);
  current.presentationEligibility = VideoPresentationEligibilityState::ELIGIBLE;
  current.presentationEligibilityReason = VideoPresentationEligibilityReason::SCHEDULER_CURRENT;
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  auto dropped = CTestRenderManagerFlushAccess::MakeFrame(2, 152, -120.0,
      FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  const auto droppedTicket = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, dropped, 2);
  CTestRenderManagerFlushAccess::SetQueued(manager, dropped);
  auto selected = CTestRenderManagerFlushAccess::MakeFrame(3, 153, -40.0,
      FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  const auto selectedTicket = CTestRenderManagerFlushAccess::AttachIssueTicket(manager, selected, 3);
  CTestRenderManagerFlushAccess::SetQueued(manager, selected);

  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager, 40.0);
  ASSERT_TRUE(snapshot);
  const auto decision = EvaluatePresentation(*snapshot);
  ASSERT_EQ(decision.type, PresentationDecisionType::SKIP);
  ASSERT_EQ(decision.reason, PresentationDecisionReason::LATE);
  ASSERT_EQ(decision.skipped, (std::vector<RenderFrameHandle>{dropped.handle}));
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());

  const auto droppedOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(
      droppedTicket, 3, static_cast<uint64_t>(dropped.handle.index));
  const auto disposition = manager.GetVideoPresentationOutputDisposition(droppedTicket,
                                                                           droppedOutput);
  EXPECT_EQ(disposition.state, VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE);
  EXPECT_EQ(disposition.reason, VideoPresentationEligibilityReason::SCHEDULER_DROPPED);
  const auto selectedOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(
      selectedTicket, 4, static_cast<uint64_t>(selected.handle.index));
  EXPECT_EQ(manager.GetVideoPresentationOutputDisposition(selectedTicket, selectedOutput).state,
            VideoPresentationEligibilityState::ELIGIBLE);
  const auto currentOutput = CTestRenderManagerFlushAccess::ExactIssueOutput(
      currentTicket, 5, static_cast<uint64_t>(current.handle.index));
  EXPECT_EQ(manager.GetVideoPresentationOutputDisposition(currentTicket, currentOutput).state,
            VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE);
}

TEST(TestRenderManagerSchedulerBoundary, LifecycleBlockedDecisionCreatesNoWork)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 151);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  manager.ClosePresentationAdmission();
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::NoAction());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::Current(manager).handle.HasGeneration());
  EXPECT_TRUE(CTestRenderManagerFlushAccess::Past(manager).handle == RenderFrameHandle{});
}

TEST(TestRenderManagerSchedulerBoundary, MultiSkipSelectedFailureIsAtomic)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(1, 161, -120.0);
  const auto second = CTestRenderManagerFlushAccess::MakeFrame(2, 162, -80.0);
  const auto selected = CTestRenderManagerFlushAccess::MakeFrame(3, 163, -40.0);
  CTestRenderManagerFlushAccess::SetQueued(manager, first);
  CTestRenderManagerFlushAccess::SetQueued(manager, second);
  CTestRenderManagerFlushAccess::SetQueued(manager, selected);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());

  KODI::VIDEO::PresentationDecision decision;
  decision.type = KODI::VIDEO::PresentationDecisionType::SKIP;
  decision.reason = KODI::VIDEO::PresentationDecisionReason::LATE;
  decision.skipped = {first.handle, second.handle};
  decision.selected = snapshot->queue[2];
  CTestRenderManagerFlushAccess::ReplaceQueuedBackendGeneration(
      manager, CTestRenderManagerFlushAccess::MakeFrame(3, 164, -40.0));

  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleHandle());
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 3U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, first.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, second.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::Past(manager).handle == RenderFrameHandle{});
}

TEST(TestRenderManagerSchedulerBoundary, DuplicateAndAliasedHandlesAreRejected)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(1, 171, -80.0);
  const auto selected = CTestRenderManagerFlushAccess::MakeFrame(2, 172, -40.0);
  CTestRenderManagerFlushAccess::SetQueued(manager, first);
  CTestRenderManagerFlushAccess::SetQueued(manager, selected);
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());

  KODI::VIDEO::PresentationDecision duplicate;
  duplicate.type = KODI::VIDEO::PresentationDecisionType::SKIP;
  duplicate.reason = KODI::VIDEO::PresentationDecisionReason::LATE;
  duplicate.skipped = {first.handle};
  duplicate.selected = snapshot->queue.front();
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, duplicate),
            CTestRenderManagerFlushAccess::StalePresentationState());
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 2U);

  snapshot->current = snapshot->queue.front();
  CTestRenderManagerFlushAccess::AliasCurrentTo(manager, first.handle);
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleHandle());
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 2U);
}

TEST(TestRenderManagerSchedulerBoundary, FailedApplicationSuppressesClockCorrection)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  clock.GetTimingSnapshot();
  clock.SetVsyncAdjust(17.0);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 181);
  CTestRenderManagerFlushAccess::SetQueued(manager, frame);
  const KODI::VIDEO::ClockCorrectionRequest correction{KODI::VIDEO::ClockCorrectionType::ADJUST,
                                                       99.0};
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager, 40.0, correction);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  CTestRenderManagerFlushAccess::ReplaceQueuedBackendGeneration(
      manager, CTestRenderManagerFlushAccess::MakeFrame(1, 182));

  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::StaleHandle());
  EXPECT_DOUBLE_EQ(clock.GetVsyncAdjust(), 17.0);
}

TEST(TestRenderManagerSchedulerBoundary,
     TimingGenerationInvalidationPreservesClockSyncAccumulatorState)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(
      manager, CTestRenderManagerFlushAccess::MakeFrame(1, 183));

  KODI::VIDEO::CircularPhaseAccumulator initialErrors;
  initialErrors.Add(125.5, 1000.0);
  const CTestRenderManagerFlushAccess::ClockSyncState initial{initialErrors, -8.25, true};
  KODI::VIDEO::CircularPhaseAccumulator proposedErrors;
  proposedErrors.Add(900.0, 1000.0);
  const CTestRenderManagerFlushAccess::ClockSyncState proposal{proposedErrors, 45.0, true};
  CTestRenderManagerFlushAccess::SetClockSyncState(manager, initial);

  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  clock.SetTimelineGeneration(2);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecisionWithClockSyncProposal(
          manager, *snapshot, decision, proposal),
      CTestRenderManagerFlushAccess::StaleTiming());

  const auto actual = CTestRenderManagerFlushAccess::GetClockSyncState(manager);
  EXPECT_EQ(actual.phaseErrors.Samples(), initial.phaseErrors.Samples());
  EXPECT_DOUBLE_EQ(actual.phaseErrors.Period(), initial.phaseErrors.Period());
  EXPECT_EQ(actual.phaseErrors.Mean(), initial.phaseErrors.Mean());
  EXPECT_DOUBLE_EQ(actual.syncOffset, initial.syncOffset);
  EXPECT_EQ(actual.enabled, initial.enabled);
}

TEST(TestRenderManagerSchedulerBoundary,
     SuccessfulApplicationCommitsClockSyncAccumulatorState)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(
      manager, CTestRenderManagerFlushAccess::MakeFrame(1, 184));

  KODI::VIDEO::CircularPhaseAccumulator initialErrors;
  initialErrors.Add(10.0, 1000.0);
  initialErrors.Add(20.0, 1000.0);
  const CTestRenderManagerFlushAccess::ClockSyncState initial{initialErrors, -1.0, true};
  KODI::VIDEO::CircularPhaseAccumulator proposedErrors;
  proposedErrors.Add(11.5, 1000.0);
  proposedErrors.Add(22.0, 1000.0);
  proposedErrors.Add(33.5, 1000.0);
  const CTestRenderManagerFlushAccess::ClockSyncState proposal{proposedErrors, 4.25, true};
  CTestRenderManagerFlushAccess::SetClockSyncState(manager, initial);

  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecisionWithClockSyncProposal(
          manager, *snapshot, decision, proposal),
      CTestRenderManagerFlushAccess::Applied());

  const auto actual = CTestRenderManagerFlushAccess::GetClockSyncState(manager);
  EXPECT_EQ(actual.phaseErrors.Samples(), proposal.phaseErrors.Samples());
  EXPECT_DOUBLE_EQ(actual.phaseErrors.Period(), proposal.phaseErrors.Period());
  EXPECT_EQ(actual.phaseErrors.Mean(), proposal.phaseErrors.Mean());
  EXPECT_DOUBLE_EQ(actual.syncOffset, proposal.syncOffset);
  EXPECT_EQ(actual.enabled, proposal.enabled);
}

TEST(TestRenderManagerSchedulerBoundary, ApplicationLockSerializesQueueMutation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(manager,
                                           CTestRenderManagerFlushAccess::MakeFrame(1, 191));
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);

  std::promise<void> attemptingMutation;
  auto lock = CTestRenderManagerFlushAccess::LockPresentation(manager);
  auto mutation = std::async(std::launch::async,
                             [&]()
                             {
                               attemptingMutation.set_value();
                               CTestRenderManagerFlushAccess::SetQueuedLocked(
                                   manager, CTestRenderManagerFlushAccess::MakeFrame(2, 192, 40.0));
                             });
  attemptingMutation.get_future().wait();
  EXPECT_EQ(CTestRenderManagerFlushAccess::ApplySchedulerDecision(manager, *snapshot, decision),
            CTestRenderManagerFlushAccess::Applied());
  lock.unlock();
  mutation.get();
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 1U);
}

TEST(TestRenderManagerSchedulerBoundary, PrepareEvaluatesExactlyOnce)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  CTestRenderManagerFlushAccess::SetQueued(manager,
                                           CTestRenderManagerFlushAccess::MakeFrame(1, 201));
  auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());

  EXPECT_EQ(CTestRenderManagerFlushAccess::EvaluateAndApplySchedulerSnapshot(manager, *snapshot),
            CTestRenderManagerFlushAccess::Applied());
  EXPECT_EQ(CTestRenderManagerFlushAccess::SchedulerEvaluationCount(manager), 1U);
}

TEST(TestRenderManagerSchedulerBoundary, StructuredDiagnosticIsCompleteAndReadOnly)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(7);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(1, 211);
  const auto retiring = CTestRenderManagerFlushAccess::MakeFrame(2, 212);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  CTestRenderManagerFlushAccess::SetRetiring(manager, retiring);
  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot.has_value());
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  const uint64_t clockGeneration = clock.GetTimingSnapshot().playbackStateGeneration;

  const auto diagnostic = CTestRenderManagerFlushAccess::Diagnostic(manager, *snapshot, decision);

  EXPECT_EQ(diagnostic.observedLifecycle, snapshot->lifecycle);
  EXPECT_EQ(diagnostic.currentLifecycle, KODI::VIDEO::PresentationLifecycleState::RUNNING);
  EXPECT_EQ(diagnostic.observedLifecycleGeneration, snapshot->observedLifecycleGeneration);
  EXPECT_EQ(diagnostic.timelineGeneration, 7U);
  EXPECT_EQ(diagnostic.playbackStateGeneration, clockGeneration);
  ASSERT_EQ(diagnostic.observedQueue.size(), 1U);
  EXPECT_EQ(diagnostic.observedQueue.front(), queued.handle);
  ASSERT_EQ(diagnostic.currentQueue.size(), 1U);
  EXPECT_EQ(diagnostic.currentQueue.front(), queued.handle);
  EXPECT_EQ(diagnostic.observedQueueOmitted, 0U);
  EXPECT_EQ(diagnostic.currentQueueOmitted, 0U);
  EXPECT_EQ(diagnostic.skippedOmitted, 0U);
  EXPECT_EQ(diagnostic.observedResources.retiringLifetimes, 1U);
  EXPECT_EQ(diagnostic.decision, decision.type);
  EXPECT_EQ(diagnostic.reason, decision.reason);
  EXPECT_EQ(CTestRenderManagerFlushAccess::DiagnosticApplicationResult(diagnostic),
            CTestRenderManagerFlushAccess::NoAction());
  EXPECT_EQ(diagnostic.slots.size(), 3U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, queued.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, retiring.handle));
  EXPECT_EQ(clock.GetTimingSnapshot().playbackStateGeneration, clockGeneration);
}

TEST(TestRenderManagerCapabilities, RenderInfoDefaultsToNoTemporalHistoryRequirement)
{
  CRenderInfo info;
  EXPECT_EQ(info.max_past_frames, 0U);
  EXPECT_EQ(info.max_future_frames, 0U);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::SupportsPresentationHistory(info));
}

TEST(TestRenderManagerReservation, FrameHandleGenerationIsExact64BitIncarnation)
{
  static_assert(
      std::is_same_v<decltype(RenderFrameHandle{}.generation), uint64_t>,
      "frame ownership generation must remain uint64_t");

  const RenderFrameHandle generationOne{2, 1};
  const RenderFrameHandle generationTwo{2, 2};
  const RenderFrameHandle otherSlot{3, 1};

  EXPECT_TRUE(generationOne.HasGeneration());
  EXPECT_FALSE((RenderFrameHandle{2, 0}.HasGeneration()));

  // Exact ownership comparison requires both slot and generation.
  EXPECT_NE(generationOne, generationTwo);
  EXPECT_NE(generationOne, otherSlot);
  EXPECT_EQ(generationOne, (RenderFrameHandle{2, 1}));
}

TEST(TestRenderManagerReservation,
     PresentationGenerationSurvivesLifecycleInvalidation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto first = manager.ReservePresentation({1, 910, 1});
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(manager.CancelPresentation(*first));

  const uint64_t generationAfterReservation =
      CTestRenderManagerFlushAccess::NextGeneration(manager);

  manager.ResetPresentation();

  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager),
            generationAfterReservation);

  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, {});

  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager),
            generationAfterReservation);

  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::RECONFIGURE}, {});

  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager),
            generationAfterReservation);
}

TEST(TestRenderManagerReservation, PresentationGenerationWrapSkipsZero)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);

  // One allocatable slot forces physical slot reuse while generation identity
  // continues independently.
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 2);

  CTestRenderManagerFlushAccess::SetNextGeneration(
      manager, std::numeric_limits<uint64_t>::max());

  const VideoPictureIdentity finalIdentity{1, 901, 1};
  const auto finalReservation = manager.ReservePresentation(finalIdentity);

  ASSERT_TRUE(finalReservation.has_value());
  EXPECT_EQ(finalReservation->handle.index, 1);
  EXPECT_EQ(finalReservation->handle.generation,
            std::numeric_limits<uint64_t>::max());
  EXPECT_NE(finalReservation->handle.generation, 0U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager), 0U);

  ASSERT_TRUE(manager.CancelPresentation(*finalReservation));

  const VideoPictureIdentity wrappedIdentity{1, 902, 1};
  const auto wrappedReservation = manager.ReservePresentation(wrappedIdentity);

  ASSERT_TRUE(wrappedReservation.has_value());
  EXPECT_EQ(wrappedReservation->handle.index, finalReservation->handle.index);
  EXPECT_EQ(wrappedReservation->handle.generation, 1U);
  EXPECT_NE(wrappedReservation->handle.generation, 0U);
  EXPECT_NE(wrappedReservation->handle, finalReservation->handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager), 2U);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::ValidateOwnershipForTest(
      manager, "presentation generation wrap"));
}

TEST(TestRenderManagerCapabilities, CurrentPresentationModelProvidesOnePastFrame)
{
  // The authoritative presentation model intentionally remains CURRENT plus
  // at most one PAST frame and no FUTURE presentation frame. Temporal history
  // is a sequence of distinct PresentationFrame identities and handles, not
  // multiple generations belonging to one decoded-frame identity.
  EXPECT_EQ(CRenderManager::PRESENTATION_PAST_FRAME_CAPACITY, 1U);
  EXPECT_EQ(CRenderManager::PRESENTATION_FUTURE_FRAME_CAPACITY, 0U);

  CRenderInfo supported;
  supported.max_past_frames = 1;
  supported.max_future_frames = 0;
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::SupportsPresentationHistory(supported));
}

TEST(TestRenderManagerCapabilities,
     TemporalHistoryUsesDistinctIdentitiesAndHandles)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto past =
      CTestRenderManagerFlushAccess::MakeFrame(1, 920);
  const auto current =
      CTestRenderManagerFlushAccess::MakeFrame(2, 921);

  ASSERT_NE(past.handle, current.handle);
  EXPECT_NE(past.identity.sequence, current.identity.sequence);

  CTestRenderManagerFlushAccess::SetPast(manager, past);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);

  const auto observedPast =
      CTestRenderManagerFlushAccess::Past(manager);
  const auto observedCurrent =
      CTestRenderManagerFlushAccess::Current(manager);

  EXPECT_EQ(observedPast.handle, past.handle);
  EXPECT_EQ(observedCurrent.handle, current.handle);
  EXPECT_NE(observedPast.handle, observedCurrent.handle);
  EXPECT_NE(observedPast.identity.sequence, observedCurrent.identity.sequence);
}

TEST(TestRenderManagerCapabilities, UnsupportedTemporalHistoryIsRejected)
{
  CRenderInfo excessivePast;
  excessivePast.max_past_frames = 2;
  excessivePast.max_future_frames = 0;
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::SupportsPresentationHistory(
          excessivePast));

  CRenderInfo futureRequired;
  futureRequired.max_past_frames = 1;
  futureRequired.max_future_frames = 1;
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::SupportsPresentationHistory(
          futureRequired));
}

TEST(TestRenderManagerResources, DistinguishesLogicalAndBackendCapacity)
{
  EXPECT_EQ(CTestRenderManagerFlushAccess::ClassifyProducerBlock(
                true, 1, RendererSubmissionCapacity::BLOCKED),
            CRenderManager::ProducerBlockReason::BACKEND_CAPACITY);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ClassifyProducerBlock(
                true, 0, RendererSubmissionCapacity::AVAILABLE),
            CRenderManager::ProducerBlockReason::LOGICAL_OWNERSHIP);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ClassifyProducerBlock(
                false, 1, RendererSubmissionCapacity::AVAILABLE),
            CRenderManager::ProducerBlockReason::ADMISSION_CLOSED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ClassifySubmissionResult(
                RendererSubmissionStatus::RETRY_LATER),
            CRenderManager::PictureSubmissionResult::BACKEND_CAPACITY_BLOCKED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ClassifySubmissionResult(
                RendererSubmissionStatus::OPERATION_BUSY),
            CRenderManager::PictureSubmissionResult::GRAPH_OPERATION_BUSY);
  EXPECT_EQ(CTestRenderManagerFlushAccess::ClassifySubmissionResult(
                RendererSubmissionStatus::BACKEND_ERROR),
            CRenderManager::PictureSubmissionResult::BACKEND_REJECTED);

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const auto resources = CTestRenderManagerFlushAccess::Resources(manager);
  EXPECT_EQ(resources.backendCapacity, RendererSubmissionCapacity::UNKNOWN);
  EXPECT_NE(resources.backendCapacity, RendererSubmissionCapacity::AVAILABLE);
}

TEST(TestRenderManagerResources, RetirementIsDistinctAndCompletionCreatesCapacity)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 2);
  const auto retiring = CTestRenderManagerFlushAccess::MakeFrame(1, 211);
  CTestRenderManagerFlushAccess::SetRetiring(manager, retiring);

  const auto blocked = CTestRenderManagerFlushAccess::Resources(manager);
  EXPECT_EQ(blocked.logicalFreeSlots, 0U);
  EXPECT_EQ(blocked.retiringLifetimes, 1U);
  EXPECT_EQ(blocked.producerBlock, CRenderManager::ProducerBlockReason::LOGICAL_OWNERSHIP);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, retiring));
  const auto available = CTestRenderManagerFlushAccess::Resources(manager);
  EXPECT_EQ(available.logicalFreeSlots, 1U);
  EXPECT_EQ(available.retiringLifetimes, 0U);
  EXPECT_EQ(available.producerBlock, CRenderManager::ProducerBlockReason::NONE);
}

TEST(TestRenderManagerResources, AdmissionClosureIsObservedWithoutReservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  manager.ClosePresentationAdmission();
  volatile std::atomic_bool stop{false};

  const auto outcome = manager.WaitForBuffer(stop, 0ms, {}, VideoPictureIdentity{1, 1, 1},
                                             CRenderManager::PresentationRequestType::NORMAL);
  EXPECT_EQ(outcome.result, CRenderManager::BufferWaitResult::ADMISSION_CLOSED);
  EXPECT_EQ(outcome.resources.logicalFreeSlots, 2U);
  EXPECT_EQ(outcome.resources.reservationSlots, 0U);
  EXPECT_EQ(outcome.resources.producerBlock, CRenderManager::ProducerBlockReason::ADMISSION_CLOSED);
}

TEST(TestRenderManagerResources, BackendBlockedCapacityDoesNotReserveOrDiscardPicture)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::RETRY_LATER,
                                   RendererSubmissionCapacity::BLOCKED);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  volatile std::atomic_bool stop{false};

  // Pending native topology is reported as backend BLOCKED. The existing
  // player path maps this bounded wait timeout to OUTPUT_AGAIN, retaining the
  // decoded picture instead of reserving a slot and submitting it too early.
  const auto outcome = manager.WaitForBuffer(stop, 0ms, {}, VideoPictureIdentity{1, 2, 3},
                                             CRenderManager::PresentationRequestType::NORMAL);
  EXPECT_EQ(outcome.result, CRenderManager::BufferWaitResult::TIMEOUT);
  EXPECT_FALSE(outcome.reservation.IsValid());
  EXPECT_EQ(outcome.resources.backendCapacity, RendererSubmissionCapacity::BLOCKED);
  EXPECT_EQ(outcome.resources.logicalFreeSlots, 2U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerResources, StaleReservationCannotMutateNewLifetime)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const VideoPictureIdentity oldIdentity{1, 1, 1};
  const auto oldReservation = manager.ReservePresentation(oldIdentity);
  ASSERT_TRUE(oldReservation.has_value());
  ASSERT_TRUE(manager.CancelPresentation(*oldReservation));
  const VideoPictureIdentity newIdentity{1, 2, 1};
  const auto newReservation = manager.ReservePresentation(newIdentity);
  ASSERT_TRUE(newReservation.has_value());

  VideoPicture oldPicture;
  oldPicture.identity = oldIdentity;
  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(oldPicture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL, *oldReservation);
  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::STALE_RESERVATION);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *newReservation));
}

TEST(TestRenderManagerResources, AdmissionClosureCancelsOnlyExactReservation)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const VideoPictureIdentity identity{1, 2, 1};
  const auto reservation = manager.ReservePresentation(identity);
  ASSERT_TRUE(reservation.has_value());
  manager.ClosePresentationAdmission();

  VideoPicture picture;
  picture.identity = identity;
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState();
  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL, *reservation);

  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::ADMISSION_CLOSED);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
}

TEST(TestRenderManagerResources, RetryableBackendBlockRestoresLogicalCapacity)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg renderMsg;
  CRenderManager manager(clock, &renderMsg);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::RETRY_LATER,
                                   RendererSubmissionCapacity::BLOCKED);
  const VideoPictureIdentity identity{1, 3, 1};
  const auto reservation = manager.ReservePresentation(identity);
  ASSERT_TRUE(reservation.has_value());
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = identity;
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;
  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL, *reservation,
                              policy);

  EXPECT_EQ(outcome.result, CRenderManager::PictureSubmissionResult::BACKEND_CAPACITY_BLOCKED);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  EXPECT_EQ(outcome.resources.backendCapacity, RendererSubmissionCapacity::BLOCKED);
  EXPECT_EQ(outcome.resources.logicalFreeSlots, 2U);

  // Re-admit the same retained decoded identity after the backend reports
  // capacity again. The failed SUBMITTING slot was cancelled above; this
  // attempt must use a fresh RenderManager reservation and execute once.
  renderer.SetSubmissionOutcome(RendererSubmissionStatus::ACCEPTED,
                                RendererSubmissionCapacity::AVAILABLE);
  const auto retryReservation = manager.ReservePresentation(identity);
  ASSERT_TRUE(retryReservation.has_value());
  const auto retried = manager.AddVideoPicture(
      picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
      CRenderManager::PresentationRequestType::NORMAL, *retryReservation, policy);
  EXPECT_EQ(retried.result, CRenderManager::PictureSubmissionResult::ACCEPTED);
  EXPECT_EQ(renderer.submissionCalls, 2);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsFree(manager, retryReservation->handle.index));
  EXPECT_TRUE(manager.Flush(false, {RenderFlushReason::SHUTDOWN}));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerBackendBoundary,
     BackendReleaseAllowsAnotherThreadToAcquirePresentationLock)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);
  renderer.blockRelease = true;

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 391);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  auto frameMove = std::async(std::launch::async, [&]() { manager.FrameMove(); });
  ASSERT_TRUE(renderer.WaitForReleaseEntry(std::chrono::seconds(1)));

  auto admissionClose =
      std::async(std::launch::async, [&]() { manager.ClosePresentationAdmission(); });
  EXPECT_EQ(admissionClose.wait_for(std::chrono::seconds(1)), std::future_status::ready);

  renderer.AllowReleaseReturn();
  frameMove.get();
  admissionClose.get();

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(manager, frame.handle.index));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerBackendBoundary,
     RendererRetirementAllowsAnotherThreadToAcquirePresentationLock)
{
  CDVDClock clock;
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE,
                                   RendererSubmissionDisposition::CALLER_RETAINED);
  renderer.blockRetirement = true;

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(
      manager, &renderer, VideoPicture{}, 0, 3);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 390, 0.0, FS_NONE, CTestRenderManagerFlushAccess::SingleMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), {},
      RendererSubmissionDisposition::CALLER_RETAINED);

  CTestRenderManagerFlushAccess::SetQueued(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RetirePresentation(
      manager, frame, RendererRetirementReason::PRESENTATION_RESET));

  auto frameMove =
      std::async(std::launch::async, [&]() { manager.FrameMove(); });

  ASSERT_TRUE(renderer.WaitForRetirementEntry(std::chrono::seconds(1)));

  auto admissionClose =
      std::async(std::launch::async,
                 [&]() { manager.ClosePresentationAdmission(); });

  EXPECT_EQ(admissionClose.wait_for(std::chrono::seconds(1)),
            std::future_status::ready);

  renderer.AllowRetirementReturn();

  frameMove.get();
  admissionClose.get();

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle, frame.handle);
  EXPECT_EQ(renderer.retirementNotifications[0].reason,
            RendererRetirementReason::PRESENTATION_RESET);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(
      manager, frame.handle.index));

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerBackendBoundary,
     AdmissionClosureRevokesInFlightSubmissionAuthorization)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE,
                                   RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.blockSubmission = true;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 392, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  auto submission = std::async(
      std::launch::async,
      [&]()
      {
        return manager.AddVideoPicture(
            picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
            CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
      });

  ASSERT_TRUE(renderer.WaitForSubmissionEntry(std::chrono::seconds(1)));

  auto admissionClose =
      std::async(std::launch::async, [&]() { manager.ClosePresentationAdmission(); });
  EXPECT_EQ(admissionClose.wait_for(std::chrono::seconds(1)), std::future_status::ready);

  renderer.AllowSubmissionReturn();
  const auto outcome = submission.get();
  admissionClose.get();

  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::PRESENTATION_AUTHORIZATION_REVOKED);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, reservation->handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 0U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasPresentationReferences(manager));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_FALSE(renderer.retirementNotifications.empty());
  EXPECT_EQ(renderer.retirementNotifications.back().handle,
            reservation->handle);

  RendererFlushResult completion;
  completion.slots.push_back(MakeFlushSlot(reservation->handle.index, reservation->handle.generation, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, completion);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerBackendBoundary,
     TimelineChangeRevokesInFlightSubmissionAuthorization)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE,
                                   RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.blockSubmission = true;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 393, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  auto submission = std::async(
      std::launch::async,
      [&]()
      {
        return manager.AddVideoPicture(
            picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
            CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
      });

  ASSERT_TRUE(renderer.WaitForSubmissionEntry(std::chrono::seconds(1)));

  clock.SetTimelineGeneration(2);
  renderer.AllowSubmissionReturn();
  const auto outcome = submission.get();

  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::PRESENTATION_AUTHORIZATION_REVOKED);
  ASSERT_EQ(renderer.sourceLifetimeAuthorities.size(), 2U);
  EXPECT_EQ(renderer.sourceLifetimeAuthorities[0], (VideoSourceLifetimeIdentity{1, 1}));
  EXPECT_EQ(renderer.sourceLifetimeAuthorities[1], (VideoSourceLifetimeIdentity{1, 2}));
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, reservation->handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 0U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasPresentationReferences(manager));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_FALSE(renderer.retirementNotifications.empty());
  EXPECT_EQ(renderer.retirementNotifications.back().handle,
            reservation->handle);

  RendererFlushResult completion;
  completion.slots.push_back(MakeFlushSlot(reservation->handle.index, reservation->handle.generation, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, completion);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerBackendBoundary,
     TimelineInvalidationPublishesLifetimeBeforeQueuedRendererFlush)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(3);
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE);

  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  CTestRenderManagerFlushAccess::ConfigureFastPath(manager, &renderer, VideoPicture{}, 0, 3);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(3, 33, 0.0);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  manager.UpdateSourceLifetimeEpoch(3, "TEST_INITIAL");

  // This is the canonical clock update performed by CVideoPlayer's seek
  // TimelineNormalizer reset. The renderer flush is deliberately only queued;
  // completion reconciliation can run before the process thread executes it.
  manager.UpdateSourceLifetimeTimeline(4, "SEEK");
  clock.SetTimelineGeneration(4);
  const bool prepared = manager.PrepareRendererFlushForAsyncExecution(
      {RenderFlushReason::TIMELINE_INVALIDATION});
  manager.UpdateSourceLifetimeEpoch(4, "FLUSH");
  const auto authorities = renderer.sourceLifetimeAuthorities;
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);

  EXPECT_TRUE(prepared);
  ASSERT_EQ(authorities.size(), 3U);
  EXPECT_EQ(authorities[0], (VideoSourceLifetimeIdentity{3, 3}));
  EXPECT_EQ(authorities[1], (VideoSourceLifetimeIdentity{3, 4}));
  EXPECT_EQ(authorities[2], (VideoSourceLifetimeIdentity{4, 4}));
}

TEST(TestRenderManagerBackendBoundary,
     ReconfigureRetiresInFlightSubmissionBeforeBackendReturns)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE,
                                   RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.blockSubmission = true;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 395, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  auto submission = std::async(
      std::launch::async,
      [&]()
      {
        return manager.AddVideoPicture(
            picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
            CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
      });

  ASSERT_TRUE(renderer.WaitForSubmissionEntry(std::chrono::seconds(1)));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));

  RendererFlushResult incomplete;
  incomplete.slots.push_back(MakeFlushSlot(reservation->handle.index, reservation->handle.generation, false, false, false, RendererReleaseStatus::PENDING));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::RECONFIGURE}, incomplete);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, reservation->handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 0U);

  renderer.AllowSubmissionReturn();
  const auto outcome = submission.get();

  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::PRESENTATION_AUTHORIZATION_REVOKED);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, reservation->handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 0U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasPresentationReferences(manager));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_FALSE(renderer.retirementNotifications.empty());
  EXPECT_EQ(renderer.retirementNotifications.back().handle,
            reservation->handle);

  RendererFlushResult completion;
  completion.slots.push_back(MakeFlushSlot(reservation->handle.index, reservation->handle.generation, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::RECONFIGURE}, completion);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerBackendBoundary,
     ResetPresentationRetiresInFlightSubmission)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE,
                                   RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.blockSubmission = true;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 396, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  auto submission = std::async(
      std::launch::async,
      [&]()
      {
        return manager.AddVideoPicture(
            picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
            CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
      });

  ASSERT_TRUE(renderer.WaitForSubmissionEntry(std::chrono::seconds(1)));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));

  auto reset = std::async(std::launch::async, [&] { manager.ResetPresentation(); });
  ASSERT_TRUE(CTestRenderManagerFlushAccess::WaitForRetiring(
      manager, reservation->handle, std::chrono::seconds(1)));
  EXPECT_EQ(reset.wait_for(0ms), std::future_status::timeout);
  renderer.AllowSubmissionReturn();
  const auto outcome = submission.get();
  reset.get();

  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::PRESENTATION_AUTHORIZATION_REVOKED);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, reservation->handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 0U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasPresentationReferences(manager));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_FALSE(renderer.retirementNotifications.empty());
  EXPECT_EQ(renderer.retirementNotifications.back().handle,
            reservation->handle);

  RendererFlushResult completion;
  completion.slots.push_back(MakeFlushSlot(reservation->handle.index, reservation->handle.generation, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, completion);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerBackendBoundary,
     ColorPolicyGenerationChangeRevokesInFlightSubmissionAuthorization)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CTestRenderMsg playerPort;
  CRenderManager manager(clock, &playerPort);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  CTestSubmissionRenderer renderer(RendererSubmissionStatus::ACCEPTED,
                                   RendererSubmissionCapacity::AVAILABLE,
                                   RendererSubmissionDisposition::BACKEND_RETAINED);
  renderer.blockSubmission = true;
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 394, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;
  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());

  volatile std::atomic_bool stop{false};
  auto submission = std::async(
      std::launch::async,
      [&]()
      {
        return manager.AddVideoPicture(
            picture, stop, EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
            CRenderManager::PresentationRequestType::NORMAL, *reservation, policy);
      });

  ASSERT_TRUE(renderer.WaitForSubmissionEntry(std::chrono::seconds(1)));

  auto candidate = CTestRenderManagerFlushAccess::PublishedColorSnapshots(manager);
  candidate.display.pqBt2020 = !candidate.display.pqBt2020;
  const auto changed =
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, candidate);

  ASSERT_GT(changed.display.generation, policy.displayGeneration);

  renderer.AllowSubmissionReturn();
  const auto outcome = submission.get();

  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::PRESENTATION_AUTHORIZATION_REVOKED);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsRetiring(manager, reservation->handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 0U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasPresentationReferences(manager));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_FALSE(renderer.retirementNotifications.empty());
  EXPECT_EQ(renderer.retirementNotifications.back().handle,
            reservation->handle);

  RendererFlushResult completion;
  completion.slots.push_back(MakeFlushSlot(reservation->handle.index, reservation->handle.generation, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, completion);

  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerSubmission, CallerRetainedBackendRejectionRestoresLogicalCapacity)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::BACKEND_ERROR,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::CALLER_RETAINED);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 401, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));

  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(picture, stop,
                              EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL,
                              *reservation, policy);

  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::BACKEND_REJECTED);
  EXPECT_EQ(renderer.submissionCalls, 1);
  EXPECT_TRUE(
      CTestRenderManagerFlushAccess::IsFree(manager, reservation->handle.index));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);
  EXPECT_EQ(outcome.resources.retiringLifetimes, 0U);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerSubmission, BackendRetainedRejectionRequiresExactRetirementCompletion)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  /*
   * Consume and cancel one generation so the retained rejection has an older,
   * valid generation against which stale completion can be tested.
   */
  const VideoPictureIdentity oldIdentity{1, 402, 1};
  const auto oldReservation = manager.ReservePresentation(oldIdentity);
  ASSERT_TRUE(oldReservation.has_value());
  ASSERT_TRUE(manager.CancelPresentation(*oldReservation));

  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::BACKEND_ERROR,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  VideoPicture picture;
  picture.sourceScanState =
      KODI::VIDEO::MakeVideoSourceScanStateFromFrame(false, false);
  picture.executionScanState =
      KODI::VIDEO::MakeVideoExecutionScanStateFromSource(
          picture.sourceScanState);
  picture.identity = {1, 403, 1};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10);
  picture.sourceColorState.encoding = {
      AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
      KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  auto policy = manager.ResolveColorPolicy(picture);
  policy.disposition = KODI::VIDEO::PolicyDisposition::SUPPORTED;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::DIRECT;
  policy.processing = {KODI::VIDEO::ProcessingPath::DIRECT};
  policy.desiredOutput.encoding = KODI::VIDEO::OutputEncoding::PQ_BT2020;
  policy.desiredOutput.mode = KODI::VIDEO::VideoOutputMode::HDR_PQ;
  policy.desiredOutput.renderTarget.peakLuminanceNits = 1000.0F;
  policy.desiredOutput.renderTarget.luminanceSource =
      KODI::VIDEO::HdrOutputLuminanceSource::PLATFORM_FALLBACK;
  policy.reason = KODI::VIDEO::PolicyReason::NONE;

  const auto reservation = manager.ReservePresentation(picture.identity);
  ASSERT_TRUE(reservation.has_value());
  ASSERT_EQ(reservation->handle.index, oldReservation->handle.index);
  ASSERT_GT(reservation->handle.generation,
            oldReservation->handle.generation);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::IsSubmitting(manager, *reservation));

  volatile std::atomic_bool stop{false};
  const auto outcome =
      manager.AddVideoPicture(picture, stop,
                              EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL,
                              *reservation, policy);

  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::BACKEND_REJECTED);
  EXPECT_EQ(renderer.submissionCalls, 1);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(
      manager, reservation->handle));
  EXPECT_EQ(outcome.resources.retiringLifetimes, 1U);
  EXPECT_EQ(outcome.resources.logicalFreeSlots, 1U);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::RetirementNotificationPending(
      manager, reservation->handle));

  CTestRenderManagerFlushAccess::DrainRetirements(manager, &renderer);

  ASSERT_EQ(renderer.retirementNotifications.size(), 1U);
  EXPECT_EQ(renderer.retirementNotifications[0].handle,
            reservation->handle);

  RendererFlushResult staleCompletion;
  staleCompletion.slots.push_back(MakeFlushSlot(oldReservation->handle.index, oldReservation->handle.generation, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, staleCompletion);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(
      manager, reservation->handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsFree(
      manager, reservation->handle.index));

  RendererFlushResult incompleteCompletion;
  incompleteCompletion.slots.push_back(MakeFlushSlot(reservation->handle.index, reservation->handle.generation, false, false, false, RendererReleaseStatus::PENDING));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION},
      incompleteCompletion);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(
      manager, reservation->handle));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::IsFree(
      manager, reservation->handle.index));

  RendererFlushResult exactCompletion;
  exactCompletion.slots.push_back(MakeFlushSlot(reservation->handle.index, reservation->handle.generation, false, false, false, RendererReleaseStatus::RELEASED));
  CTestRenderManagerFlushAccess::Apply(
      manager, {RenderFlushReason::TIMELINE_INVALIDATION}, exactCompletion);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsFree(
      manager, reservation->handle.index));
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerResources, TimeoutObservesWithoutChangingOwnership)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(1, 221);
  const auto current = CTestRenderManagerFlushAccess::MakeFrame(2, 222);
  const auto past = CTestRenderManagerFlushAccess::MakeFrame(3, 223);
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);
  CTestRenderManagerFlushAccess::SetCurrent(manager, current);
  CTestRenderManagerFlushAccess::SetPast(manager, past);
  volatile std::atomic_bool stop{false};

  const auto outcome = manager.WaitForBuffer(stop, 0ms, {}, VideoPictureIdentity{1, 222, 1},
                                             CRenderManager::PresentationRequestType::NORMAL);
  EXPECT_EQ(outcome.result, CRenderManager::BufferWaitResult::TIMEOUT);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsQueued(manager, queued.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::Past(manager).handle, past.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::QueuedCount(manager), 1U);
}

TEST(TestRenderManagerResources, AuthoritativeCompletionWakesBlockedProducer)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 2);
  const auto retiring = CTestRenderManagerFlushAccess::MakeFrame(1, 231);
  CTestRenderManagerFlushAccess::SetRetiring(manager, retiring);
  volatile std::atomic_bool stop{false};
  std::promise<void> waiting;
  std::atomic_bool announced{false};

  auto waiter = std::async(std::launch::async,
                           [&]()
                           {
                             return manager.WaitForBuffer(
                                 stop, 500ms,
                                 [&]()
                                 {
                                   if (!announced.exchange(true))
                                     waiting.set_value();
                                   return false;
                                 },
                                 VideoPictureIdentity{1, 232, 1},
                                 CRenderManager::PresentationRequestType::NORMAL);
                           });
  waiting.get_future().wait();
  manager.NotifyWaitForBuffer();
  EXPECT_EQ(waiter.wait_for(0ms), std::future_status::timeout);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, retiring));

  const auto outcome = waiter.get();
  EXPECT_EQ(outcome.result, CRenderManager::BufferWaitResult::AVAILABLE);
  EXPECT_TRUE(outcome.reservation.IsValid());
  EXPECT_FALSE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, retiring));
}

// S0-F characterization: joins the real scheduler/slot transitions, application wake
// signal and Wayland render gate. It deliberately does not run CApplication::Run or
// claim physical GPU completion; CompleteRetirement supplies the fixture's exact
// terminal-release evidence, as in AuthoritativeCompletionWakesBlockedProducer.
TEST(TestRenderManagerResources, DueSourceMaintenanceDoesNotRequireCallbackPermission)
{
  using Access = CTestRenderManagerFlushAccess;
  using WaylandAccess = KODI::WINDOWING::WAYLAND::TEST::WaylandVulkanOutputRealizationTestAccess;
  struct AppPortScope
  {
    std::shared_ptr<CAppInboundProtocol> previous{CServiceBroker::GetAppPort()};
    std::shared_ptr<CAppInboundProtocol> port{
        std::make_shared<CAppInboundProtocol>(g_application)};
    AppPortScope() { CServiceBroker::RegisterAppPort(port); }
    ~AppPortScope()
    {
      CServiceBroker::RegisterAppPort(previous);
      port->Close();
    }
  } app;
  KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan system;
  WaylandAccess::SetFrameCallbackGateForTesting(system, [](uint64_t& generation)
  {
    generation = 0;
    return false;
  });

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  Access::ConfigurePool(manager, 3);
  const auto current = Access::MakeFrame(2, 1559, -33366.0);
  const auto queued = Access::MakeFrame(1, 1560, -16683.0);
  Access::SetCurrent(manager, current);
  Access::SetSubmitting(manager, queued);
  const auto wakeGeneration = app.port->WorkAvailable().Snapshot();
  ASSERT_EQ(Access::CommitQueued(manager, queued), Access::TransitionSuccess());
  ASSERT_FALSE(system.PrepareRenderFrame());

  const auto snapshot = Access::SchedulerSnapshot(manager, 16683.0);
  ASSERT_TRUE(snapshot);
  const auto decision = KODI::VIDEO::EvaluatePresentation(*snapshot);
  ASSERT_TRUE(decision.selected);
  ASSERT_EQ(decision.selected->handle, queued.handle);
  EXPECT_FALSE(app.port->WorkAvailable().WaitForChangeFor(wakeGeneration, 0ms));
  EXPECT_TRUE(Access::IsCurrent(manager, current.handle));

  volatile std::atomic_bool stop{false};
  std::promise<void> entered;
  std::atomic_bool announced{false};
  auto producer = std::async(std::launch::async, [&]
  {
    return manager.WaitForBuffer(stop, 5s, [&]
    {
      if (!announced.exchange(true))
        entered.set_value();
      return false;
    }, VideoPictureIdentity{1, 1561, 1}, CRenderManager::PresentationRequestType::NORMAL);
  });
  entered.get_future().wait();
  manager.NotifyWaitForBuffer();
  EXPECT_EQ(producer.wait_for(0ms), std::future_status::timeout);
  EXPECT_FALSE(app.port->WorkAvailable().WaitForChangeFor(wakeGeneration, 0ms));

  // Explicit owner service can apply the already qualified decision without a
  // callback or presentation grant. Selection alone must not release the old lease.
  EXPECT_EQ(Access::ApplySchedulerDecision(manager, *snapshot, decision), Access::Applied());
  EXPECT_TRUE(Access::IsCurrent(manager, queued.handle));
  EXPECT_TRUE(Access::IsRetiring(manager, current.handle));
  EXPECT_EQ(producer.wait_for(0ms), std::future_status::timeout);
  EXPECT_FALSE(system.PrepareRenderFrame());

  EXPECT_TRUE(Access::CompleteRetirement(manager, current));
  const auto outcome = producer.get();
  EXPECT_EQ(outcome.result, CRenderManager::BufferWaitResult::AVAILABLE);
  EXPECT_EQ(outcome.reservation.handle.index, current.handle.index);
  EXPECT_NE(outcome.reservation.handle.generation, current.handle.generation);
  EXPECT_FALSE(Access::CompleteRetirement(manager, current));
  EXPECT_FALSE(system.PrepareRenderFrame());
  EXPECT_TRUE(manager.CancelPresentation(outcome.reservation));
}

TEST(TestRenderManagerSubmission, TimelineZeroIdentityCannotReserveSubmitOrConsumeGeneration)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);

  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE,
      RendererSubmissionDisposition::BACKEND_RETAINED);
  CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer);

  const auto resourcesBefore = CTestRenderManagerFlushAccess::Resources(manager);
  const uint64_t generationBefore =
      CTestRenderManagerFlushAccess::NextGeneration(manager);

  VideoPicture picture;
  picture.identity = {1, 404, 0};
  picture.sourceColorState = CTestRenderManagerFlushAccess::SourceState();

  EXPECT_TRUE(picture.identity.HasDecodedIdentity());
  EXPECT_FALSE(picture.identity.HasTimelineIdentity());
  EXPECT_FALSE(picture.identity.IsPresentationAdmissible());

  const auto reservation = manager.ReservePresentation(picture.identity);
  EXPECT_FALSE(reservation.has_value());

  const auto resourcesAfterReservation =
      CTestRenderManagerFlushAccess::Resources(manager);
  EXPECT_EQ(resourcesAfterReservation.logicalFreeSlots,
            resourcesBefore.logicalFreeSlots);
  EXPECT_EQ(resourcesAfterReservation.reservationSlots,
            resourcesBefore.reservationSlots);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager),
            generationBefore);

  volatile std::atomic_bool stop{false};
  const CRenderManager::PresentationReservation invalidReservation;
  const auto outcome =
      manager.AddVideoPicture(picture, stop,
                              EINTERLACEMETHOD::VS_INTERLACEMETHOD_NONE,
                              CRenderManager::PresentationRequestType::NORMAL,
                              invalidReservation);

  EXPECT_EQ(outcome.result,
            CRenderManager::PictureSubmissionResult::INVALID_IDENTITY);
  EXPECT_EQ(renderer.submissionCalls, 0);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager),
            generationBefore);

  const auto resourcesAfterSubmission =
      CTestRenderManagerFlushAccess::Resources(manager);
  EXPECT_EQ(resourcesAfterSubmission.logicalFreeSlots,
            resourcesBefore.logicalFreeSlots);
  EXPECT_EQ(resourcesAfterSubmission.reservationSlots,
            resourcesBefore.reservationSlots);
  EXPECT_EQ(resourcesAfterSubmission.retiringLifetimes,
            resourcesBefore.retiringLifetimes);
  EXPECT_EQ(CTestRenderManagerFlushAccess::CountTransient(manager), 0);

  CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
}

TEST(TestRenderManagerResources, RepeatedObservationIsIdempotent)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 3);
  const uint64_t generation = CTestRenderManagerFlushAccess::NextGeneration(manager);
  const auto first = CTestRenderManagerFlushAccess::Resources(manager);
  const auto second = CTestRenderManagerFlushAccess::Resources(manager);

  EXPECT_EQ(first.logicalFreeSlots, second.logicalFreeSlots);
  EXPECT_EQ(first.reservationSlots, second.reservationSlots);
  EXPECT_EQ(first.retiringLifetimes, second.retiringLifetimes);
  EXPECT_EQ(first.backendCapacity, second.backendCapacity);
  EXPECT_EQ(first.producerBlock, second.producerBlock);
  EXPECT_EQ(CTestRenderManagerFlushAccess::NextGeneration(manager), generation);
}


// CORRECTED-PHASE-5-SLICE-5F-CENTRAL-FANOUT-TESTS
namespace
{
using AuthorityEvent =
    KODI::VIDEO::VideoAuthorityRevocationEvent;
using AuthorityScope =
    KODI::VIDEO::VideoAuthorityRevocationScope;
using AuthorityTarget =
    KODI::VIDEO::VideoAuthorityRevocationTarget;
using AuthorityOutcome =
    KODI::VIDEO::VideoAuthorityTargetOutcome;

bool HasSameOutputAdapterPreparationForTest(
    const KODI::VIDEO::VideoOutputAdapterPreparation& left,
    const KODI::VIDEO::VideoOutputAdapterPreparation& right)
{
  return left.surface.generation == right.surface.generation &&
         left.surface.encoding == right.surface.encoding &&
         left.surface.channelDepth == right.surface.channelDepth &&
         left.surface.range == right.surface.range &&
         left.surface.nativeHlg == right.surface.nativeHlg &&
         left.metadata.generation == right.metadata.generation &&
         left.metadata.encoding == right.metadata.encoding &&
         left.metadata.primaries == right.metadata.primaries &&
         left.metadata.transfer == right.metadata.transfer &&
         left.metadata.range == right.metadata.range &&
         left.metadata.staticMetadata == right.metadata.staticMetadata &&
         left.metadata.nativeHlg == right.metadata.nativeHlg &&
         left.metadata.preparedResourceGeneration ==
             right.metadata.preparedResourceGeneration &&
         left.metadata.kind == right.metadata.kind &&
         left.target.generation == right.target.generation &&
         left.target.executionContextGeneration ==
             right.target.executionContextGeneration &&
         left.target.encoding == right.target.encoding &&
         left.target.range == right.target.range &&
         left.target.allocationWidth == right.target.allocationWidth &&
         left.target.allocationHeight == right.target.allocationHeight &&
         left.target.format == right.target.format &&
         left.target.nativeHlg == right.target.nativeHlg &&
         left.gui.generation == right.gui.generation &&
         left.gui.encoding == right.gui.encoding &&
         left.gui.sdrReferenceWhiteNits ==
             right.gui.sdrReferenceWhiteNits &&
         left.gui.range == right.gui.range &&
         left.gui.nativeHlg == right.gui.nativeHlg &&
         left.gui.preparedResourceGeneration == right.gui.preparedResourceGeneration;
}

class CTestRenderManagerDeferredTarget final
  : public KODI::VIDEO::IVideoAuthorityDeferredTarget
{
public:
  using Handler = std::function<
      KODI::VIDEO::VideoAuthorityTargetResult(
          const KODI::VIDEO::
              VideoAuthorityDeferredTargetRequest&)>;

  explicit CTestRenderManagerDeferredTarget(
      AuthorityTarget target,
      Handler handler = {})
    : m_target(target), m_handler(std::move(handler))
  {
  }

  AuthorityTarget GetTarget() const noexcept override
  {
    return m_target;
  }

  KODI::VIDEO::VideoAuthorityDeferredBindingKind
  GetBindingKind() const noexcept override
  {
    return KODI::VIDEO::
        VideoAuthorityDeferredBindingKind::TEST_ONLY;
  }

  KODI::VIDEO::VideoAuthorityTargetResult Revoke(
      const KODI::VIDEO::VideoAuthorityDeferredTargetRequest&
          request) override
  {
    ++calls;
    if (m_handler)
      return m_handler(request);

    return {
        m_target,
        AuthorityOutcome::NO_OBLIGATION,
        KODI::VIDEO::VideoAuthorityTargetObligation::NONE,
        KODI::VIDEO::VideoAuthorityTargetFailureReason::NONE,
        std::nullopt};
  }

  size_t calls{0};

private:
  AuthorityTarget m_target;
  Handler m_handler;
};

const KODI::VIDEO::VideoAuthorityTargetResult*
FindAuthorityResult(
    const CTestRenderManagerFlushAccess::AuthorityExecution&
        execution,
    AuthorityTarget target)
{
  const auto it = std::find_if(
      execution.transaction.targetResults.begin(),
      execution.transaction.targetResults.end(),
      [target](const auto& result)
      {
        return result.target == target;
      });

  return it == execution.transaction.targetResults.end()
             ? nullptr
             : &*it;
}

struct AuthorityEventCase
{
  AuthorityEvent event;
  AuthorityScope scopes;
};

const std::array<AuthorityEventCase, 13>
    AUTHORITY_EVENT_CASES{{
        {AuthorityEvent::TIMELINE_INVALIDATION,
         AuthorityScope::PRESENTATION |
             AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION},
        {AuthorityEvent::PRESENTATION_RESET,
         AuthorityScope::PRESENTATION |
             AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION},
        {AuthorityEvent::RENDERER_RECONFIGURE,
         AuthorityScope::PRESENTATION |
             AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION |
             AuthorityScope::POLICY_QUALIFICATION},
        {AuthorityEvent::SHUTDOWN,
         AuthorityScope::ADMISSION |
             AuthorityScope::PRESENTATION |
             AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION},
        {AuthorityEvent::COLOR_POLICY_CHANGE,
         AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION |
             AuthorityScope::POLICY_QUALIFICATION},
        {AuthorityEvent::OUTPUT_ADAPTER_CHANGE,
         AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION |
             AuthorityScope::OUTPUT_TRANSITION},
        {AuthorityEvent::CURRENT_PRESENTATION_LOST,
         AuthorityScope::PRESENTATION |
             AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION},
        {AuthorityEvent::OWNERSHIP_CONTAINMENT,
         AuthorityScope::ADMISSION |
         AuthorityScope::PRESENTATION |
             AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION},
        {AuthorityEvent::NEWER_OUTPUT_AUTHORIZATION,
         AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::OUTPUT_TRANSITION},
        {AuthorityEvent::PLATFORM_CAPABILITY_LOSS,
         AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION},
        {AuthorityEvent::SURFACE_REPLACEMENT,
         AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION},
        {AuthorityEvent::FLUSH_PRESERVE,
         AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION |
             AuthorityScope::POLICY_QUALIFICATION},
        {AuthorityEvent::FLUSH_INVALIDATE,
         AuthorityScope::PRESENTATION |
             AuthorityScope::CURRENT_OUTPUT |
             AuthorityScope::OUTPUT_SHADOW |
             AuthorityScope::PLATFORM_PREPARATION |
             AuthorityScope::POLICY_QUALIFICATION},
    }};
} // namespace

TEST(TestRenderManagerAuthorityFanout,
     EveryOfficialEventProducesValidatedExactTransaction)
{
  for (const auto& eventCase : AUTHORITY_EVENT_CASES)
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

    const bool admissionAlreadyClosed =
        KODI::VIDEO::HasVideoAuthorityRevocationScopes(
            eventCase.scopes, AuthorityScope::ADMISSION);

    const auto execution =
        CTestRenderManagerFlushAccess::
            CompleteAuthorityTransaction(
                manager,
                {eventCase.event, eventCase.scopes},
                admissionAlreadyClosed);

    ASSERT_TRUE(execution)
        << KODI::VIDEO::ToString(eventCase.event);
    EXPECT_TRUE(execution->summary.mappingValid)
        << KODI::VIDEO::ToString(eventCase.event);
    EXPECT_EQ(
        execution->summary.validation,
        KODI::VIDEO::
            VideoAuthorityTargetValidationStatus::VALID)
        << KODI::VIDEO::ToString(eventCase.event);

    const auto* rules =
        KODI::VIDEO::GetVideoAuthorityRevocationTargetRules(
            eventCase.event);
    ASSERT_NE(rules, nullptr);
    ASSERT_EQ(
        execution->transaction.applicableTargets.size(),
        rules->size());
    ASSERT_EQ(
        execution->transaction.targetResults.size(),
        rules->size());

    for (size_t index = 0; index < rules->size(); ++index)
    {
      EXPECT_EQ(
          execution->transaction.applicableTargets[index],
          (*rules)[index].target);
      EXPECT_EQ(
          execution->transaction.targetResults[index].target,
          (*rules)[index].target);

      if (KODI::VIDEO::IsVideoAuthorityDeferredTarget(
              (*rules)[index].target))
      {
        EXPECT_EQ(
            execution->transaction.targetResults[index].outcome,
            AuthorityOutcome::TARGET_UNAVAILABLE);
      }
    }
  }
}

TEST(TestRenderManagerAuthorityFanout,
     ManagerOwnsTestBindingWithoutProductionClaim)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);

  auto owner =
      std::make_shared<CTestRenderManagerDeferredTarget>(
          AuthorityTarget::PREPARING_RESOURCE_OWNER);

  const auto registration =
      manager.RegisterDeferredAuthorityTarget(
          AuthorityTarget::PREPARING_RESOURCE_OWNER,
          owner);

  ASSERT_EQ(
      registration.status,
      KODI::VIDEO::
          VideoAuthorityDeferredRegistrationStatus::
              REGISTERED);
  ASSERT_TRUE(registration.registration);
  EXPECT_EQ(
      registration.binding.state,
      KODI::VIDEO::VideoAuthorityDeferredBindingState::
          TEST_ADAPTER_BOUND);
  EXPECT_TRUE(registration.binding.HasInvocationBinding());
  EXPECT_FALSE(registration.binding.IsProductionBound());

  const auto managerBinding =
      manager.DeferredAuthorityTargetBinding(
          AuthorityTarget::PREPARING_RESOURCE_OWNER);
  EXPECT_EQ(
      managerBinding.state,
      KODI::VIDEO::VideoAuthorityDeferredBindingState::
          TEST_ADAPTER_BOUND);
  EXPECT_FALSE(managerBinding.IsProductionBound());

  EXPECT_EQ(
      manager
          .UnregisterDeferredAuthorityTarget(
              *registration.registration)
          .status,
      KODI::VIDEO::
          VideoAuthorityDeferredUnregistrationStatus::
              UNREGISTERED);
}

TEST(TestRenderManagerAuthorityFanout,
     DeferredCallbackRunsUnlockedOnceAndKeepsRuleOrder)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  bool locksAvailable{false};
  auto owner =
      std::make_shared<CTestRenderManagerDeferredTarget>(
          AuthorityTarget::PREPARING_RESOURCE_OWNER,
          [&](const auto&)
          {
            locksAvailable =
                CTestRenderManagerFlushAccess::
                    StatePresentationAndShadowLocksAreAvailable(
                        manager);
            return KODI::VIDEO::VideoAuthorityTargetResult{
                AuthorityTarget::PREPARING_RESOURCE_OWNER,
                AuthorityOutcome::NO_OBLIGATION,
                KODI::VIDEO::
                    VideoAuthorityTargetObligation::NONE,
                KODI::VIDEO::
                    VideoAuthorityTargetFailureReason::NONE,
                std::nullopt};
          });

  const auto registration =
      manager.RegisterDeferredAuthorityTarget(
          AuthorityTarget::PREPARING_RESOURCE_OWNER,
          owner);
  ASSERT_EQ(
      registration.status,
      KODI::VIDEO::
          VideoAuthorityDeferredRegistrationStatus::
              REGISTERED);

  const KODI::VIDEO::VideoAuthorityRevocationRequest request{
      AuthorityEvent::PLATFORM_CAPABILITY_LOSS,
      AuthorityScope::CURRENT_OUTPUT |
          AuthorityScope::OUTPUT_SHADOW |
          AuthorityScope::PLATFORM_PREPARATION};

  const auto execution =
      CTestRenderManagerFlushAccess::
          CompleteAuthorityTransaction(
              manager, request);
  ASSERT_TRUE(execution);

  EXPECT_TRUE(locksAvailable);
  EXPECT_EQ(owner->calls, 1U);

  const auto* result =
      FindAuthorityResult(
          *execution,
          AuthorityTarget::PREPARING_RESOURCE_OWNER);
  ASSERT_NE(result, nullptr);
  EXPECT_EQ(result->outcome, AuthorityOutcome::NO_OBLIGATION);

  const auto* rules =
      KODI::VIDEO::GetVideoAuthorityRevocationTargetRules(
          request.event);
  ASSERT_NE(rules, nullptr);
  for (size_t index = 0; index < rules->size(); ++index)
  {
    EXPECT_EQ(
        execution->transaction.targetResults[index].target,
        (*rules)[index].target);
  }
}

TEST(TestRenderManagerAuthorityFanout,
     SurfaceAndImageDescriptionMailboxesRemainDistinct)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);

  auto surface =
      std::make_shared<CTestRenderManagerDeferredTarget>(
          AuthorityTarget::SURFACE_ACTIVATION_MAILBOX);
  auto image =
      std::make_shared<CTestRenderManagerDeferredTarget>(
          AuthorityTarget::
              IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);

  const auto surfaceRegistration =
      manager.RegisterDeferredAuthorityTarget(
          AuthorityTarget::SURFACE_ACTIVATION_MAILBOX,
          surface);
  const auto imageRegistration =
      manager.RegisterDeferredAuthorityTarget(
          AuthorityTarget::
              IMAGE_DESCRIPTION_ACTIVATION_MAILBOX,
          image);

  ASSERT_TRUE(surfaceRegistration.registration);
  ASSERT_TRUE(imageRegistration.registration);

  EXPECT_EQ(
      manager
          .UnregisterDeferredAuthorityTarget(
              *surfaceRegistration.registration)
          .status,
      KODI::VIDEO::
          VideoAuthorityDeferredUnregistrationStatus::
              UNREGISTERED);

  EXPECT_EQ(
      manager
          .DeferredAuthorityTargetBinding(
              AuthorityTarget::SURFACE_ACTIVATION_MAILBOX)
          .state,
      KODI::VIDEO::VideoAuthorityDeferredBindingState::
          REVOCATION_INTERFACE_AVAILABLE);
  EXPECT_EQ(
      manager
          .DeferredAuthorityTargetBinding(
              AuthorityTarget::
                  IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
          .state,
      KODI::VIDEO::VideoAuthorityDeferredBindingState::
          TEST_ADAPTER_BOUND);
}

TEST(TestRenderManagerAuthorityFanout,
     MissingLocalFinalizationFailsClosed)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto execution =
      CTestRenderManagerFlushAccess::
          ExecuteUnfinalizedAuthorityTransaction(
              manager,
              {AuthorityEvent::TIMELINE_INVALIDATION,
               AuthorityScope::PRESENTATION |
                   AuthorityScope::CURRENT_OUTPUT |
                   AuthorityScope::OUTPUT_SHADOW |
                   AuthorityScope::PLATFORM_PREPARATION});

  ASSERT_TRUE(execution);
  EXPECT_TRUE(execution->summary.mappingValid);
  EXPECT_FALSE(execution->summary.logicalRevocationComplete);

  const auto* admission =
      FindAuthorityResult(
          *execution,
          AuthorityTarget::ADMISSION_SUBMISSION);
  const auto* current =
      FindAuthorityResult(
          *execution,
          AuthorityTarget::CURRENT_PRESENTATION);

  ASSERT_NE(admission, nullptr);
  ASSERT_NE(current, nullptr);
  EXPECT_EQ(admission->outcome, AuthorityOutcome::FAILED);
  EXPECT_EQ(current->outcome, AuthorityOutcome::FAILED);
}

TEST(TestRenderManagerAuthorityFanout,
     CurrentResultsAreGenerationExactForTimelineInvalidationFlush)
{
  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

    const auto submitting =
        CTestRenderManagerFlushAccess::MakeFrame(1, 31001);
    CTestRenderManagerFlushAccess::SetSubmitting(
        manager, submitting);

    const auto execution =
        CTestRenderManagerFlushAccess::
            PrepareRendererFlushExecution(
                manager,
                RenderFlushReason::TIMELINE_INVALIDATION);
    ASSERT_TRUE(execution);

    const auto* admission =
        FindAuthorityResult(
            *execution,
            AuthorityTarget::ADMISSION_SUBMISSION);
    ASSERT_NE(admission, nullptr);
    EXPECT_EQ(admission->outcome, AuthorityOutcome::LOGICAL_AUTHORITY_REVOKED);
  }

  {
    CDVDClock clock;
    clock.SetTimelineGeneration(1);
    CRenderManager manager(clock, nullptr);
    CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

    const auto current =
        CTestRenderManagerFlushAccess::MakeFrame(1, 31002);
    CTestRenderManagerFlushAccess::SetCurrent(
        manager, current);

    const auto execution =
        CTestRenderManagerFlushAccess::
            PrepareRendererFlushExecution(
                manager,
                RenderFlushReason::TIMELINE_INVALIDATION);
    ASSERT_TRUE(execution);

    const auto* currentResult =
        FindAuthorityResult(
            *execution,
            AuthorityTarget::CURRENT_PRESENTATION);
    ASSERT_NE(currentResult, nullptr);
    EXPECT_EQ(
        currentResult->outcome,
        AuthorityOutcome::CLEANUP_PENDING);
    ASSERT_TRUE(currentResult->cleanup);
    ASSERT_TRUE(currentResult->cleanup->identity);
    EXPECT_EQ(
        currentResult->cleanup->identity->ownerIdentity,
        static_cast<uint64_t>(current.handle.index));
    EXPECT_EQ(
        currentResult->cleanup->identity->resourceGeneration,
        current.handle.generation);
  }
}

TEST(TestRenderManagerAuthorityFanout,
     TimelineDiscardUsesCentralDeferredFanout)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto owner =
      std::make_shared<CTestRenderManagerDeferredTarget>(
          AuthorityTarget::PREPARING_RESOURCE_OWNER);
  ASSERT_EQ(
      manager
          .RegisterDeferredAuthorityTarget(
              AuthorityTarget::PREPARING_RESOURCE_OWNER,
              owner)
          .status,
      KODI::VIDEO::
          VideoAuthorityDeferredRegistrationStatus::
              REGISTERED);

  CTestRenderManagerFlushAccess::DiscardTimeline(manager);
  EXPECT_EQ(owner->calls, 1U);

  CTestRenderManagerFlushAccess::DiscardForStarvation(manager);
  EXPECT_EQ(owner->calls, 1U);

  CTestRenderManagerFlushAccess::DiscardForPreserveFlush(manager);
  EXPECT_EQ(owner->calls, 2U);
}

TEST(TestRenderManagerAuthorityFanout,
     PreserveFlushRevokesStaleOutputAuthorityAndRetainsLkg)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  static_cast<void>(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, {}));
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(
      1, 41001, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), AuthoritativeOutputPolicy(manager));
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(
      2, 41002, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
      manager, current, 1));
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);

  auto preparing = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::PREPARING_RESOURCE_OWNER);
  auto surface = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::SURFACE_ACTIVATION_MAILBOX);
  auto image = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  auto active = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY);

  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(AuthorityTarget::PREPARING_RESOURCE_OWNER,
                                                     preparing)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(AuthorityTarget::SURFACE_ACTIVATION_MAILBOX,
                                                     surface)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(
                    AuthorityTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, image)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(
                    AuthorityTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, active)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);

  CTestRenderManagerFlushAccess::DiscardForPreserveFlush(manager);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, queued.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, queued.handle.index),
            queued.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::PolicyInputAuthorityState(manager),
            KODI::VIDEO::VideoColorPolicySnapshotAuthorityState::REVOKED);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager), 2U);
  EXPECT_EQ(preparing->calls, 1U);
  EXPECT_EQ(surface->calls, 1U);
  EXPECT_EQ(image->calls, 1U);
  EXPECT_EQ(active->calls, 0U);
}

TEST(TestRenderManagerAuthorityFanout,
     OrdinaryBufferStarvationRetiresQueuedWithoutFlushFanout)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  static_cast<void>(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, {}));
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(
      1, 41501, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), AuthoritativeOutputPolicy(manager));
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(
      2, 41502, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
      manager, current, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);

  auto preparing = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::PREPARING_RESOURCE_OWNER);
  auto surface = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::SURFACE_ACTIVATION_MAILBOX);
  auto image = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  auto active = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY);

  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(AuthorityTarget::PREPARING_RESOURCE_OWNER,
                                                     preparing)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(AuthorityTarget::SURFACE_ACTIVATION_MAILBOX,
                                                     surface)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(
                    AuthorityTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, image)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(
                    AuthorityTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, active)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);

  CTestRenderManagerFlushAccess::DiscardForStarvation(manager);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsCurrent(manager, current.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, queued.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, queued.handle.index),
            queued.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::PolicyInputAuthorityState(manager),
            KODI::VIDEO::VideoColorPolicySnapshotAuthorityState::CURRENT);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager), 1U);
  EXPECT_EQ(preparing->calls, 0U);
  EXPECT_EQ(surface->calls, 0U);
  EXPECT_EQ(image->calls, 0U);
  EXPECT_EQ(active->calls, 0U);
}

TEST(TestRenderManagerAuthorityFanout,
     InvalidateFlushRevokesStaleOutputAuthorityAndRetiresPresentation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  static_cast<void>(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, {}));
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto current = CTestRenderManagerFlushAccess::MakeFrame(
      1, 42001, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), AuthoritativeOutputPolicy(manager));
  const auto queued = CTestRenderManagerFlushAccess::MakeFrame(
      2, 42002, 0.0, FS_NONE, 0, CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), AuthoritativeOutputPolicy(manager));
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(
      manager, current, 1));
  CTestRenderManagerFlushAccess::SetQueued(manager, queued);

  auto preparing = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::PREPARING_RESOURCE_OWNER);
  auto surface = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::SURFACE_ACTIVATION_MAILBOX);
  auto image = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX);
  auto active = std::make_shared<CTestRenderManagerDeferredTarget>(
      AuthorityTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY);

  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(AuthorityTarget::PREPARING_RESOURCE_OWNER,
                                                     preparing)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(AuthorityTarget::SURFACE_ACTIVATION_MAILBOX,
                                                     surface)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(
                    AuthorityTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX, image)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);
  ASSERT_EQ(manager.RegisterDeferredAuthorityTarget(
                    AuthorityTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY, active)
                .status,
            KODI::VIDEO::VideoAuthorityDeferredRegistrationStatus::REGISTERED);

  manager.ResetPresentationForFlush();

  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, current.handle));
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, queued.handle));
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, current.handle.index),
            current.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::BackendHandle(manager, queued.handle.index),
            queued.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::PolicyInputAuthorityState(manager),
            KODI::VIDEO::VideoColorPolicySnapshotAuthorityState::REVOKED);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowAuthorization(manager));
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager), 2U);
  EXPECT_EQ(preparing->calls, 1U);
  EXPECT_EQ(surface->calls, 1U);
  EXPECT_EQ(image->calls, 1U);
  EXPECT_EQ(active->calls, 1U);
}

TEST(TestRenderManagerAuthorityFanout,
     TimelineInvalidationRendererFlushUsesTimelineInvalidationAuthorityExactlyOnce)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  static_cast<void>(CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, {}));

  const auto facts = CTestRenderManagerFlushAccess::PrepareRendererFlush(
      manager, RenderFlushReason::TIMELINE_INVALIDATION);
  ASSERT_TRUE(facts);

  using Event = KODI::VIDEO::VideoAuthorityRevocationEvent;
  using Scope = KODI::VIDEO::VideoAuthorityRevocationScope;
  EXPECT_EQ(facts->event, Event::TIMELINE_INVALIDATION);
  EXPECT_TRUE(KODI::VIDEO::HasVideoAuthorityRevocationScopes(
      facts->scopes, Scope::PRESENTATION | Scope::CURRENT_OUTPUT |
                         Scope::OUTPUT_SHADOW | Scope::PLATFORM_PREPARATION));
  EXPECT_EQ(facts->retirementReason,
            RendererRetirementReason::TIMELINE_INVALIDATION);
  EXPECT_FALSE(facts->policyInputResult);
  EXPECT_EQ(CTestRenderManagerFlushAccess::PolicyInputAuthorityState(manager),
            KODI::VIDEO::VideoColorPolicySnapshotAuthorityState::CURRENT);
}

TEST(TestRenderManagerAuthorityFanout,
     OutputAdapterChangePreservesNewPreparation)
{
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  const auto preparation =
      CTestRenderManagerFlushAccess::OutputPreparation();

  // Initial adoption establishes facts; there is no prior adapter tuple to
  // revoke. The replacement below is the actual OUTPUT_ADAPTER_CHANGE path.
  EXPECT_FALSE(CTestRenderManagerFlushAccess::
                   PublishOutputPreparationExecution(manager, preparation));

  auto replacement = preparation;
  ++replacement.surface.generation;
  const auto execution =
      CTestRenderManagerFlushAccess::
          PublishOutputPreparationExecution(
              manager, replacement);
  ASSERT_TRUE(execution);
  EXPECT_EQ(
      execution->summary.validation,
      KODI::VIDEO::
          VideoAuthorityTargetValidationStatus::VALID);

  const auto accepted =
      CTestRenderManagerFlushAccess::
          AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  EXPECT_TRUE(
      HasSameOutputAdapterPreparationForTest(
          *accepted, replacement));

  const auto* collector =
      FindAuthorityResult(
          *execution,
          AuthorityTarget::OUTPUT_PREPARATION_COLLECTOR);
  ASSERT_NE(collector, nullptr);
  EXPECT_EQ(
      collector->outcome,
      AuthorityOutcome::NO_OBLIGATION);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::
          OutputPreparationCollectorGeneration(manager),
      1U);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::
          StoredOutputPreparationComponents(manager),
      0U);
}




TEST(TestRenderManagerOutputPreparation,
     ProducerSnapshotsPopulateCollectorThroughCentralSeam)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8830);
  const auto producer = MakeStage6ProducerSnapshots();

  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager),
      3U);
  const auto surface =
      CTestRenderManagerFlushAccess::StoredSurfacePreparationPublication(manager);
  const auto target =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  const auto gui =
      CTestRenderManagerFlushAccess::StoredGuiPreparationPublication(manager);
  ASSERT_TRUE(surface);
  ASSERT_TRUE(target);
  ASSERT_TRUE(gui);

  EXPECT_EQ(surface->publicationGeneration,
            producer.surface.publicationGeneration);
  EXPECT_EQ(gui->publicationGeneration, producer.gui.publicationGeneration);
  EXPECT_NE(target->publicationGeneration,
            producer.target.publicationGeneration);
  EXPECT_EQ(
      target->publicationGeneration,
      CTestRenderManagerFlushAccess::TargetLogicalPublicationGeneration(manager));
  EXPECT_EQ(target->identity.epoch, frame.identity.epoch);
  EXPECT_EQ(target->identity.sequence, frame.identity.sequence);
  EXPECT_EQ(target->identity.timelineGeneration,
            frame.identity.timelineGeneration);
  EXPECT_EQ(target->handle, frame.handle);
  EXPECT_EQ(target->rendererGeneration,
            frame.colorPolicy.rendererGeneration);
  EXPECT_EQ(target->executionContextGeneration,
            producer.target.facts.executionContextGeneration);
}

TEST(TestRenderManagerOutputPreparation,
     DirectSdrPublishesNativeMetadataWithoutImageDescriptionCommand)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  auto frame = ConfigureStage4ACurrent(manager, 88305);
  frame.colorPolicy = AuthoritativeOutputPolicy(manager, OutputEncoding::SDR_BT709);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  const auto producer = MakeNativeSdrProducerSnapshots();

  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);

  const auto metadata =
      CTestRenderManagerFlushAccess::StoredMetadataPreparationPublication(manager);
  ASSERT_TRUE(metadata);
  EXPECT_EQ(metadata->kind, OutputMetadataPreparationKind::NATIVE_SDR);
  EXPECT_EQ(metadata->preparedResourceGeneration, 0U);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->metadata.kind, OutputMetadataPreparationKind::NATIVE_SDR);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::LastOutputImageDescriptionPreparationCommand(
                   manager));
}

TEST(TestRenderManagerOutputPreparation,
     SameFrameProducerSnapshotCollectionIsIdempotent)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8831);
  const auto producer = MakeStage6ProducerSnapshots();

  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  const auto firstTarget =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(firstTarget);
  const uint64_t firstLogical =
      CTestRenderManagerFlushAccess::TargetLogicalPublicationGeneration(manager);

  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  const auto secondTarget =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(secondTarget);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::TargetLogicalPublicationGeneration(manager),
      firstLogical);
  EXPECT_EQ(secondTarget->publicationGeneration,
            firstTarget->publicationGeneration);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::StoredSurfacePreparationPublication(manager)
          ->publicationGeneration,
      producer.surface.publicationGeneration);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::StoredGuiPreparationPublication(manager)
          ->publicationGeneration,
      producer.gui.publicationGeneration);
}

TEST(TestRenderManagerOutputPreparation,
     PerFrameRenderTargetProgressDoesNotReissueStableOutputPreparation)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  auto firstFrame = ConfigureStage4ACurrent(manager, 8832);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, firstFrame, 1));
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);

  const auto firstProducer = MakeStage6ProducerSnapshots();
  const auto firstFacts = MakeStage4APublications(firstFrame);
  ASSERT_EQ(manager.PublishOutputImageDescriptionPreparation(
                firstFacts.metadata,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, firstFrame, firstProducer.surface, firstProducer.target, firstProducer.gui);
  ASSERT_EQ(platform->commands.size(), 1U);
  const auto firstPreparation = platform->commands.back();
  const auto firstAccepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(firstAccepted);
  const auto initialAuthorization =
      CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(initialAuthorization);
  const auto qualification =
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager);

  auto nextFrame = CTestRenderManagerFlushAccess::MakeFrame(
      0, firstFrame.identity.sequence + 1, 1.0 / 60.0, FS_NONE,
      CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), firstFrame.colorPolicy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, nextFrame);
  auto nextProducer = firstProducer;
  auto nextFacts = firstFacts;
  ++nextFacts.metadata.publicationGeneration;
  EXPECT_EQ(manager.PublishOutputImageDescriptionPreparation(
                nextFacts.metadata,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::UNCHANGED);
  ++nextProducer.target.publicationGeneration;
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, nextFrame, nextProducer.surface, nextProducer.target, nextProducer.gui);

  ASSERT_EQ(platform->commands.size(), 1U)
      << "a new frame-local T must not create a new stable output preparation transaction";
  EXPECT_EQ(platform->commands.back().requestGeneration, firstPreparation.requestGeneration);
  EXPECT_EQ(platform->commands.back().transitionGeneration,
            firstPreparation.transitionGeneration);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager),
            qualification);
  const auto nextAccepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(nextAccepted);
  EXPECT_TRUE(HasSameOutputAdapterEnvironment(*firstAccepted, *nextAccepted));
  const auto authorizationAfterFrameProgress =
      CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(authorizationAfterFrameProgress);
  EXPECT_EQ(authorizationAfterFrameProgress->mailboxGeneration,
            initialAuthorization->mailboxGeneration);
  EXPECT_EQ(authorizationAfterFrameProgress->qualificationGeneration,
            initialAuthorization->qualificationGeneration);

  auto changedFrame = CTestRenderManagerFlushAccess::MakeFrame(
      0, nextFrame.identity.sequence + 1, 2.0 / 60.0, FS_NONE,
      CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), nextFrame.colorPolicy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, changedFrame);
  auto changedProducer = nextProducer;
  auto changedFacts = nextFacts;
  ++changedFacts.metadata.publicationGeneration;
  EXPECT_EQ(manager.PublishOutputImageDescriptionPreparation(
                changedFacts.metadata,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::UNCHANGED);
  ++changedProducer.target.publicationGeneration;
  changedProducer.target.facts.allocationWidth += 64;
  ASSERT_TRUE(changedProducer.target.IsValid());
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, changedFrame, changedProducer.surface, changedProducer.target,
      changedProducer.gui);

  const auto changedAccepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(changedAccepted);
  EXPECT_FALSE(HasSameOutputAdapterEnvironment(*nextAccepted, *changedAccepted));
  EXPECT_EQ(platform->commands.size(), 1U)
      << "target allocation changes the adapter environment, but not the image-description intent";
  EXPECT_EQ(platform->commands.back().requestGeneration, firstPreparation.requestGeneration);
  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerSchedulerBoundary,
     FrameLocalTargetGenerationAdvanceDoesNotRevokePersistentOutputAuthority)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto first = CTestRenderManagerFlushAccess::MakeFrame(1, 88321, 0.0);
  first.colorPolicy = AuthoritativeOutputPolicy(manager, OutputEncoding::SDR_BT709);
  const auto preparation = CTestRenderManagerFlushAccess::OutputPreparation(
      OutputEncoding::SDR_BT709);
  CTestRenderManagerFlushAccess::SetOutputAdapterPreparationSnapshotForTest(manager, preparation);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, first,
                                                                                     1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  const auto initialCommand = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(initialCommand);
  const auto initialQualification =
      CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager);

  auto nextPreparation = preparation;
  ++nextPreparation.target.generation;
  CTestRenderManagerFlushAccess::SetOutputAdapterPreparationSnapshotForTest(manager,
                                                                             nextPreparation);
  auto next = CTestRenderManagerFlushAccess::MakeFrame(2, first.identity.sequence + 1, 0.0);
  next.colorPolicy = first.colorPolicy;
  CTestRenderManagerFlushAccess::SetQueued(manager, next);
  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot);
  const auto decision = EvaluatePresentation(*snapshot);
  ASSERT_EQ(decision.type, PresentationDecisionType::PRESENT);
  const auto applied = CTestRenderManagerFlushAccess::ApplyValidatedSchedulerDecision(
      manager, *snapshot, decision);
  EXPECT_EQ(applied.result, CTestRenderManagerFlushAccess::Applied());
  const auto nextCommand = CTestRenderManagerFlushAccess::OutputAuthorization(manager, next, 1);
  EXPECT_FALSE(applied.revocation)
      << "a new exact frame-local T generation is not a persistent output-authority revocation; "
      << "event=" << (applied.revocation ? static_cast<int>(applied.revocation->event) : -1)
      << " scopes=" << (applied.revocation ? static_cast<int>(applied.revocation->scopes) : 0)
      << " oldPreparation=" << initialCommand->preparation.has_value()
      << " newPreparation=" << (nextCommand && nextCommand->preparation.has_value())
      << " policySame="
      << (nextCommand && HasSameQualifiedOutputPolicyContract(initialCommand->policy,
                                                              nextCommand->policy))
      << " environmentSame="
      << (nextCommand && initialCommand->preparation && nextCommand->preparation &&
          HasSameOutputAdapterEnvironment(*initialCommand->preparation,
                                          *nextCommand->preparation))
      << " oldT=" << (initialCommand->preparation ? initialCommand->preparation->target.generation : 0)
      << " newT=" << (nextCommand && nextCommand->preparation
                           ? nextCommand->preparation->target.generation
                           : 0);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowQualificationGeneration(manager),
            initialQualification);
  const auto commandAfterFrameAdvance =
      CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(commandAfterFrameAdvance);
  EXPECT_EQ(commandAfterFrameAdvance->mailboxGeneration, initialCommand->mailboxGeneration);
  EXPECT_EQ(commandAfterFrameAdvance->qualificationGeneration,
            initialCommand->qualificationGeneration);
}

TEST(TestRenderManagerSchedulerBoundary,
     MissingFramePreparationDoesNotRevokePersistentOutputAuthority)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto first = CTestRenderManagerFlushAccess::MakeFrame(1, 88331, 0.0);
  first.colorPolicy = AuthoritativeOutputPolicy(manager, OutputEncoding::SDR_BT709);
  const auto preparation = CTestRenderManagerFlushAccess::OutputPreparation(
      OutputEncoding::SDR_BT709);
  CTestRenderManagerFlushAccess::SetOutputAdapterPreparationSnapshotForTest(manager, preparation);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetCurrentAndPublishOutputAuthorization(manager, first,
                                                                                     1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  const auto stable = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(stable);
  ASSERT_TRUE(stable->preparation);

  auto next = CTestRenderManagerFlushAccess::MakeFrame(2, first.identity.sequence + 1, 0.0);
  next.colorPolicy = first.colorPolicy;
  CTestRenderManagerFlushAccess::ClearOutputAdapterPreparationSnapshotForTest(manager);
  CTestRenderManagerFlushAccess::SetQueued(manager, next);
  const auto snapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(snapshot);
  const auto decision = EvaluatePresentation(*snapshot);
  ASSERT_EQ(decision.type, PresentationDecisionType::PRESENT);

  const auto applied = CTestRenderManagerFlushAccess::ApplyValidatedSchedulerDecision(
      manager, *snapshot, decision);
  EXPECT_EQ(applied.result, CTestRenderManagerFlushAccess::Applied());
  EXPECT_FALSE(applied.revocation)
      << "missing frame-local T/adapter evidence is not a persistent output change";
  const auto waitingCommand =
      CTestRenderManagerFlushAccess::OutputAuthorization(manager, next, 1);
  ASSERT_TRUE(waitingCommand);
  EXPECT_FALSE(waitingCommand->preparation);
  const auto retained = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(retained);
  EXPECT_EQ(retained->mailboxGeneration, stable->mailboxGeneration);
  EXPECT_EQ(retained->qualificationGeneration, stable->qualificationGeneration);

  auto nextPreparation = preparation;
  ++nextPreparation.target.generation;
  CTestRenderManagerFlushAccess::SetOutputAdapterPreparationSnapshotForTest(manager,
                                                                             nextPreparation);
  auto following = CTestRenderManagerFlushAccess::MakeFrame(3, next.identity.sequence + 1, 0.0);
  following.colorPolicy = first.colorPolicy;
  CTestRenderManagerFlushAccess::SetQueued(manager, following);
  const auto followingSnapshot = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(followingSnapshot);
  const auto followingDecision = EvaluatePresentation(*followingSnapshot);
  ASSERT_EQ(followingDecision.type, PresentationDecisionType::PRESENT);
  const auto followingApplied = CTestRenderManagerFlushAccess::ApplyValidatedSchedulerDecision(
      manager, *followingSnapshot, followingDecision);
  EXPECT_EQ(followingApplied.result, CTestRenderManagerFlushAccess::Applied());
  EXPECT_FALSE(followingApplied.revocation)
      << "once exact preparation returns with the same physical contract, frame progression "
         "continues without creating a replacement output lifetime";
  const auto afterPreparation = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(afterPreparation);
  EXPECT_EQ(afterPreparation->mailboxGeneration, stable->mailboxGeneration);
  EXPECT_EQ(afterPreparation->qualificationGeneration, stable->qualificationGeneration);
}


TEST(TestRenderManagerOutputPreparation,
     QualifiedNativePresentationConsumesOnlyCommonAuthorityAfterBackendProof)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);

  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 88314);

  // A native-presentation observation can exist only for a qualified renderer
  // execution lifetime. Use the existing renderer lifecycle test seam so the
  // manager, rather than this test, mints the execution generation.
  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  // Ensure an ASSERT later in this test cannot leave RenderManager pointing at
  // the stack renderer during teardown.
  struct RendererDetachGuard
  {
    CRenderManager& manager;

    ~RendererDetachGuard()
    {
      (void)CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr);
    }
  } rendererDetach{manager};

  const auto rendererExecutionGeneration =
      CTestRenderManagerFlushAccess::RendererExecutionGeneration(manager);
  ASSERT_NE(rendererExecutionGeneration, 0U);

  // GetVideoPresentationInfo exposes renderer capabilities only when their
  // publication belongs to the exact current renderer execution lifetime.
  RendererPresentationCapabilities capabilities;
  capabilities.rendererExecutionGeneration = rendererExecutionGeneration;
  CTestRenderManagerFlushAccess::PublishRendererCapabilities(manager, capabilities);

  const auto presentation = manager.GetVideoPresentationInfo();
  ASSERT_TRUE(presentation.IsCurrent());
  ASSERT_EQ(presentation.handle, frame.handle);
  ASSERT_EQ(presentation.identity.epoch, frame.identity.epoch);
  ASSERT_EQ(presentation.identity.sequence, frame.identity.sequence);
  ASSERT_EQ(presentation.identity.timelineGeneration,
            frame.identity.timelineGeneration);
  ASSERT_NE(presentation.rendererCapabilities.rendererExecutionGeneration, 0U);

  // Create a valid output authority in a deliberately independent identity
  // domain. The native-present draw and output authorization do not have to
  // originate from the same frame.
  CurrentOutputAuthorizationCommand command;
  command.authorization = {
      OutputAuthorizationOwner::PRESENTATION,
      {17, 41, 23},
      {3, 41},
      101,
      102,
      103, std::nullopt};

  command.policy.desiredOutput.encoding = OutputEncoding::SDR_BT709;
  command.policy.desiredOutput.mode = VideoOutputMode::SDR;
  command.policy.rendererGeneration = 101;
  command.policy.displayGeneration = 102;
  command.policy.settingsGeneration = 103;

  const auto stableCommand =
      CTestRenderManagerFlushAccess::PublishStableOutputAuthorizationCommand(
          manager, command);

  ASSERT_TRUE(stableCommand);
  ASSERT_TRUE(stableCommand->IsTransportValid());
  ASSERT_NE(stableCommand->mailboxGeneration, 0U);
  ASSERT_NE(stableCommand->qualificationGeneration, 0U);

  // Establish the required prior exact FS8/render record. Deliberately do NOT
  // publish OutputPreparation / EGL surface evidence here. PA3 requires the
  // backend's QualifiedNativePresentationSubmissionObservation to be the physical proof.
  VideoRuntimeQualificationEvidence evidence;
  evidence.event = "render-success";
  evidence.outcome = VideoRuntimeQualificationOutcome::PASS;
  evidence.renderQualified = true;
  evidence.processingTarget = "RGBA16_FLOAT_OR_BETTER";

  manager.PublishVideoRuntimeQualification(evidence);

  const auto before =
      CTestRenderManagerFlushAccess::RuntimeQualificationRecords(manager).size();
  ASSERT_NE(before, 0U);

  const QualifiedNativePresentationSubmissionObservation nativePresentation{
      71,
      presentation.identity,
      presentation.handle,
      presentation.rendererCapabilities.rendererExecutionGeneration,
      *stableCommand};

  ASSERT_TRUE(nativePresentation.IsValid());

  manager.ObserveQualifiedNativePresentationSubmission(nativePresentation);

  const auto& accepted =
      CTestRenderManagerFlushAccess::RuntimeQualificationRecords(manager);

  ASSERT_EQ(accepted.size(), before + 1);
  EXPECT_EQ(accepted.back().presentation.handle, presentation.handle);
  EXPECT_EQ(accepted.back().presentation.identity.epoch,
            presentation.identity.epoch);
  EXPECT_EQ(accepted.back().presentation.identity.sequence,
            presentation.identity.sequence);
  EXPECT_EQ(accepted.back().presentation.identity.timelineGeneration,
            presentation.identity.timelineGeneration);
  EXPECT_EQ(accepted.back().evidence.event, "wayland-commit");
  EXPECT_EQ(accepted.back().evidence.waylandCommitted, "COMMITTED");
  EXPECT_EQ(accepted.back().evidence.waylandGeneration, "71");
  EXPECT_EQ(accepted.back().evidence.waylandAvailability,
            VideoRuntimeEvidenceAvailability::AVAILABLE);

  // The physical backend proof does not weaken common output-authority
  // currentness. An otherwise valid observation carrying a different command
  // generation must not create a new qualification record.
  auto mismatchedCommand = nativePresentation;
  mismatchedCommand.publicationGeneration = 72;
  mismatchedCommand.outputCommand.mailboxGeneration++;

  ASSERT_TRUE(mismatchedCommand.IsValid());

  const auto acceptedCount = accepted.size();
  manager.ObserveQualifiedNativePresentationSubmission(mismatchedCommand);

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::RuntimeQualificationRecords(manager).size(),
      acceptedCount);
}

TEST(TestRenderManagerOutputPreparation,
     AcceptedSurfaceFeedsRuntimeQualificationWithPhysicalLifetime)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 88315);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  VideoRuntimeQualificationEvidence evidence;
  evidence.event = "render-success";
  evidence.outcome = VideoRuntimeQualificationOutcome::PASS;
  evidence.renderQualified = true;
  evidence.processingTarget = "RGBA16_FLOAT_OR_BETTER";
  manager.PublishVideoRuntimeQualification(evidence);

  auto producer = MakeStage6ProducerSnapshots();
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  const auto& firstRecords = CTestRenderManagerFlushAccess::RuntimeQualificationRecords(manager);
  ASSERT_EQ(firstRecords.size(), 2U);
  EXPECT_EQ(firstRecords.back().evidence.eglChannelDepth, "10");
  EXPECT_EQ(firstRecords.back().evidence.eglSurfaceGeneration, "11");
  EXPECT_EQ(firstRecords.back().evidence.processingTarget, "RGBA16_FLOAT_OR_BETTER");
  EXPECT_EQ(firstRecords.back().evidence.waylandCommitted, "UNKNOWN");
  EXPECT_NE(firstRecords.back().Serialize().find("physical_depth=UNKNOWN_NOT_OBSERVABLE"),
            std::string::npos);

  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  EXPECT_EQ(CTestRenderManagerFlushAccess::RuntimeQualificationRecords(manager).size(), 2U);

  producer.surface.publicationGeneration = 12;
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  const auto& replacementRecords =
      CTestRenderManagerFlushAccess::RuntimeQualificationRecords(manager);
  ASSERT_EQ(replacementRecords.size(), 3U);
  EXPECT_EQ(replacementRecords.back().evidence.eglChannelDepth, "10");
  EXPECT_EQ(replacementRecords.back().evidence.eglSurfaceGeneration, "12");

  producer.surface.publicationGeneration = 13;
  producer.surface.facts.availability = OutputPreparationAvailability::INCOMPLETE;
  producer.surface.facts.channelDepth = 0;
  producer.surface.facts.range.reset();
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  const auto& retiredRecords = CTestRenderManagerFlushAccess::RuntimeQualificationRecords(manager);
  ASSERT_EQ(retiredRecords.size(), 4U);
  EXPECT_EQ(retiredRecords.back().evidence.eglChannelDepth, "UNKNOWN");
  EXPECT_EQ(retiredRecords.back().evidence.eglSurfaceGeneration, "UNKNOWN");
}

TEST(TestRenderManagerOutputPreparation,
     EquivalentFrameAdvancesOnlyLogicalTargetPublication)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);

  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery.status =
      DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.outputEnvironment.rangeStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus =
      OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;

  const auto published =
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);

  auto policy = CTestRenderManagerFlushAccess::OutputPolicy();
  policy.rendererGeneration = published.renderer.generation;
  policy.displayGeneration = published.display.generation;
  policy.settingsGeneration = published.settings.generation;
  policy.outputEnvironment = published.outputEnvironment;
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 8832, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  CTestRenderManagerFlushAccess::SetQueued(manager, first);
  auto scheduler = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(scheduler);
  auto decision = KODI::VIDEO::EvaluatePresentation(*scheduler);
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(
          manager, *scheduler, decision),
      CTestRenderManagerFlushAccess::Applied());
  const auto stableOutputAuthority =
      CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(stableOutputAuthority);
  EXPECT_EQ(stableOutputAuthority->authorization.identity.sequence, first.identity.sequence);

  const auto producer = MakeStage6ProducerSnapshots();
  const uint64_t collectorGeneration =
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager);
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, first, producer.surface, producer.target, producer.gui);
  const auto firstTarget =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(firstTarget);
  const uint64_t firstSemantic =
      CTestRenderManagerFlushAccess::StoredRenderTargetSemanticGeneration(manager);

  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      2, 8833, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  CTestRenderManagerFlushAccess::SetQueued(manager, second);
  scheduler = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(scheduler);
  decision = KODI::VIDEO::EvaluatePresentation(*scheduler);
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(
          manager, *scheduler, decision),
      CTestRenderManagerFlushAccess::Applied());
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager),
      collectorGeneration);

  // Reuse the exact producer snapshot. A new exact frame advances only
  // RenderManager's logical collector ordering.
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, second, producer.surface, producer.target, producer.gui);
  const auto secondTarget =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(secondTarget);

  EXPECT_GT(secondTarget->publicationGeneration,
            firstTarget->publicationGeneration);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::StoredRenderTargetSemanticGeneration(manager),
      firstSemantic);
  EXPECT_EQ(secondTarget->identity.sequence, second.identity.sequence);
  EXPECT_EQ(secondTarget->handle, second.handle);
  EXPECT_EQ(secondTarget->executionContextGeneration,
            firstTarget->executionContextGeneration);
  EXPECT_EQ(producer.target.publicationGeneration, 21U);
}

TEST(TestRenderManagerOutputPreparation,
     PostRenderCollectionReadsTargetAfterRendererUpdate)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8834);
  const auto producer = MakeStage6ProducerSnapshots();

  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));

  renderer.renderUpdateObserver =
      [&]
      {
        renderer.outputPreparationTargetSnapshot = producer.target;
      };
  renderer.outputPreparationTargetSnapshotObserver =
      [&]
      {
        EXPECT_EQ(renderer.renderUpdateCalls, 1);
      };

  EXPECT_EQ(renderer.outputPreparationTargetSnapshotReads, 0);
  renderer.RenderUpdate(0, 0, false, 0, 255);
  ASSERT_EQ(renderer.renderUpdateCalls, 1);

  CTestRenderManagerFlushAccess::CollectOutputPreparationProducerSnapshotsAfterRender(
      manager, frame);

  EXPECT_EQ(renderer.outputPreparationTargetSnapshotReads, 1);
  const auto target =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(target);
  EXPECT_EQ(target->identity.sequence, frame.identity.sequence);
  EXPECT_EQ(target->handle, frame.handle);
  EXPECT_EQ(target->executionContextGeneration,
            producer.target.facts.executionContextGeneration);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerOutputPreparation,
     BlockedVideoProductionPathPreparesExactTargetBeforeCollectingIt)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 88345);
  const auto producer = MakeStage6ProducerSnapshots();

  CTestSubmissionRenderer renderer(
      RendererSubmissionStatus::ACCEPTED,
      RendererSubmissionCapacity::AVAILABLE);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, &renderer));
  renderer.qualifiedOutputTargetPreparationObserver =
      [&](const RenderFrameHandle& handle)
      {
        EXPECT_EQ(handle, frame.handle);
        renderer.outputPreparationTargetSnapshot = producer.target;
      };

  CTestRenderManagerFlushAccess::PrepareQualifiedOutputTargetBeforePresentationAdmission(
      manager, frame);

  EXPECT_EQ(renderer.qualifiedOutputTargetPreparationCalls, 1);
  EXPECT_EQ(renderer.preparedQualifiedOutputTargetHandle, frame.handle);
  EXPECT_EQ(renderer.renderUpdateCalls, 0);
  EXPECT_EQ(renderer.outputPreparationTargetSnapshotReads, 1);
  const auto target =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(target);
  EXPECT_EQ(target->identity.epoch, frame.identity.epoch);
  EXPECT_EQ(target->identity.sequence, frame.identity.sequence);
  EXPECT_EQ(target->identity.timelineGeneration, frame.identity.timelineGeneration);
  EXPECT_EQ(target->handle, frame.handle);
  EXPECT_EQ(target->executionContextGeneration,
            producer.target.facts.executionContextGeneration);

  EXPECT_TRUE(CTestRenderManagerFlushAccess::SetRenderer(manager, nullptr));
}

TEST(TestRenderManagerOutputPreparation,
     UnavailableTargetSnapshotClearsExactTargetQualification)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8835);
  auto producer = MakeStage6ProducerSnapshots();

  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  auto target =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(target);
  ASSERT_EQ(target->availability, OutputPreparationAvailability::AVAILABLE);
  ASSERT_TRUE(
      CTestRenderManagerFlushAccess::HasExactStoredRenderTargetQualification(
          manager, frame, producer.target.facts.executionContextGeneration));

  ++producer.target.publicationGeneration;
  producer.target.facts.availability = OutputPreparationAvailability::INCOMPLETE;
  producer.target.facts.executionContextGeneration = 0;
  producer.target.facts.encoding = OutputEncoding::INVALID;
  producer.target.facts.range.reset();
  producer.target.facts.allocationWidth = 0;
  producer.target.facts.allocationHeight = 0;
  ASSERT_TRUE(producer.target.IsValid());

  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);

  target =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(target);
  EXPECT_EQ(target->availability, OutputPreparationAvailability::INCOMPLETE);
  EXPECT_EQ(target->executionContextGeneration, 0U);
  const auto executionContext =
      CTestRenderManagerFlushAccess::StoredRenderTargetExecutionContextGeneration(
          manager);
  ASSERT_TRUE(executionContext);
  EXPECT_EQ(*executionContext, 0U);
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::HasExactStoredRenderTargetQualification(
          manager, frame, 0));
}

TEST(TestRenderManagerOutputPreparation,
     EquivalentFrameReplacementPreservesCollectorLifetime)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  static_cast<void>(
      CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, {}));
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  const auto policy = CTestRenderManagerFlushAccess::OutputPolicy();
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 8820, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);

  CTestRenderManagerFlushAccess::SetQueued(manager, first);
  auto scheduler = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(scheduler);
  auto decision = KODI::VIDEO::EvaluatePresentation(*scheduler);
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(
          manager, *scheduler, decision),
      CTestRenderManagerFlushAccess::Applied());

  const uint64_t collectorGeneration =
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager);
  ASSERT_NE(collectorGeneration, 0U);

  const auto firstPublications = MakeStage4APublications(first);
  ASSERT_EQ(
      manager
          .PublishOutputSurfacePreparation(
              firstPublications.surface, collectorGeneration)
          .status,
      OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager),
      1U);

  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      2, 8821, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);

  CTestRenderManagerFlushAccess::SetQueued(manager, second);
  scheduler = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(scheduler);
  decision = KODI::VIDEO::EvaluatePresentation(*scheduler);
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(
          manager, *scheduler, decision),
      CTestRenderManagerFlushAccess::Applied());

  EXPECT_EQ(
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager),
      collectorGeneration);
  EXPECT_EQ(
      CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager),
      1U);
}

TEST(TestRenderManagerOutputPreparation,
     NewerFrameQualificationDoesNotMapCollectorOrPreparingOwner)
{
  using namespace KODI::VIDEO;

  const auto* rules = GetVideoAuthorityRevocationTargetRules(
      VideoAuthorityRevocationEvent::NEWER_OUTPUT_AUTHORIZATION);
  ASSERT_NE(rules, nullptr);

  const auto mapped =
      [&](VideoAuthorityRevocationTarget target)
      {
        for (const auto& rule : *rules)
        {
          if (rule.target == target)
            return true;
        }
        return false;
      };

  ASSERT_EQ(rules->size(), 1U);
  EXPECT_TRUE(mapped(
      VideoAuthorityRevocationTarget::OUTPUT_SHADOW_AUTHORIZATION));
  EXPECT_FALSE(mapped(
      VideoAuthorityRevocationTarget::OUTPUT_PREPARATION_COLLECTOR));
  EXPECT_FALSE(mapped(
      VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER));
  EXPECT_FALSE(mapped(
      VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX));
  EXPECT_FALSE(mapped(
      VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX));
  EXPECT_FALSE(mapped(
      VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY));
  EXPECT_FALSE(mapped(
      VideoAuthorityRevocationTarget::CLEANUP_OBLIGATION_REPORTER));
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     EquivalentFrameReplacementDoesNotDispatchPhysicalPreparation)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 5);
  const auto authoritativePolicy = AuthoritativeOutputPolicy(manager);
  CTestRenderManagerFlushAccess::SetOutputPreparation(
      manager, CTestRenderManagerFlushAccess::OutputPreparation());

  auto policy = authoritativePolicy;
  policy.execution = KODI::VIDEO::ColorExecutionDisposition::QUALIFIED;
  policy.processing.path = KODI::VIDEO::ProcessingPath::COLOR_PROCESSOR;
  auto firstSource = CTestRenderManagerFlushAccess::SourceState(
      KODI::VIDEO::VideoSourceClassification::HDR10_PLUS);
  firstSource.encoding = {AVCOL_PRI_BT2020, AVCOL_TRC_SMPTE2084, AVCOL_SPC_BT2020_NCL,
                          KODI::VIDEO::VideoColorRange::LIMITED, AVCHROMA_LOC_LEFT};
  firstSource.dynamicMetadata.hdr10Plus = {KODI::VIDEO::DynamicMetadataStatus::VALID,
                                           KODI::VIDEO::DynamicMetadataRole::PRIMARY, true,
                                           {1, 2, 3}};
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 8810, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      firstSource, policy);

  CTestRenderManagerFlushAccess::SetQueued(manager, first);
  auto scheduler = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(scheduler);
  auto decision = KODI::VIDEO::EvaluatePresentation(*scheduler);
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(
          manager, *scheduler, decision),
      CTestRenderManagerFlushAccess::Applied());

  const auto stableOutputAuthority =
      CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(stableOutputAuthority);
  EXPECT_EQ(stableOutputAuthority->authorization.identity.sequence, first.identity.sequence);

  auto platform =
      std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);

  const auto firstPublications = MakeStage4APublications(first);
  const uint64_t firstCollectorGeneration =
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager);

  ASSERT_EQ(
      manager
          .PublishOutputSurfacePreparation(
              firstPublications.surface, firstCollectorGeneration)
          .status,
      OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_TRUE(platform->commands.empty());

  ASSERT_EQ(
      manager
          .PublishVideoRenderTargetPreparation(
              firstPublications.target, firstCollectorGeneration)
          .status,
      OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);
  const uint64_t firstSemanticGeneration =
      CTestRenderManagerFlushAccess::StoredRenderTargetSemanticGeneration(manager);

  // Replace the current frame with one carrying the same output policy and the
  // same physical surface/target facts. Its dynamic payload remains exact to
  // the renderer, but it must not revoke stable physical-output authority.
  auto secondSource = firstSource;
  secondSource.dynamicMetadata.hdr10Plus.payload = {4, 5, 6, 7};
  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      2, 8811, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      secondSource, policy);
  ASSERT_NE(first.sourceColorState.dynamicMetadata.hdr10Plus.payload,
            second.sourceColorState.dynamicMetadata.hdr10Plus.payload);

  CTestRenderManagerFlushAccess::SetQueued(manager, second);
  scheduler = CTestRenderManagerFlushAccess::SchedulerSnapshot(manager);
  ASSERT_TRUE(scheduler);
  decision = KODI::VIDEO::EvaluatePresentation(*scheduler);
  ASSERT_EQ(
      CTestRenderManagerFlushAccess::ApplySchedulerDecision(
          manager, *scheduler, decision),
      CTestRenderManagerFlushAccess::Applied());

  const uint64_t secondCollectorGeneration =
      CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(
          manager);
  ASSERT_EQ(secondCollectorGeneration, firstCollectorGeneration);

  const auto retainedOutputAuthority =
      CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(retainedOutputAuthority);
  EXPECT_EQ(retainedOutputAuthority->mailboxGeneration,
            stableOutputAuthority->mailboxGeneration);
  EXPECT_EQ(retainedOutputAuthority->qualificationGeneration,
            stableOutputAuthority->qualificationGeneration);
  EXPECT_EQ(retainedOutputAuthority->authorization.identity.sequence, first.identity.sequence);

  // The physical tuple remains stable while the collector moves its exact
  // per-frame render-target qualification to the second frame.
  ASSERT_EQ(platform->commands.size(), 1U);

  auto secondPublications = MakeStage4APublications(second);
  // The physical producer lifetime is unchanged. Advance only the collector's
  // logical target-publication ordering so exact frame qualification can move.
  secondPublications.target.publicationGeneration =
      firstPublications.target.publicationGeneration + 1;

  // This is an exact-authority change, not a new physical target.
  EXPECT_EQ(secondPublications.target.executionContextGeneration,
            firstPublications.target.executionContextGeneration);
  EXPECT_EQ(secondPublications.target.encoding,
            firstPublications.target.encoding);
  EXPECT_EQ(secondPublications.target.range, firstPublications.target.range);
  EXPECT_EQ(secondPublications.target.allocationWidth,
            firstPublications.target.allocationWidth);
  EXPECT_EQ(secondPublications.target.allocationHeight,
            firstPublications.target.allocationHeight);
  EXPECT_EQ(secondPublications.target.format, firstPublications.target.format);
  EXPECT_EQ(secondPublications.target.nativeHlg,
            firstPublications.target.nativeHlg);
  EXPECT_NE(secondPublications.target.identity.sequence,
            firstPublications.target.identity.sequence);
  EXPECT_NE(secondPublications.target.handle, firstPublications.target.handle);

  // Persistent surface facts remain live in the preserved collector.
  ASSERT_EQ(platform->commands.size(), 1U);

  ASSERT_EQ(
      manager
          .PublishVideoRenderTargetPreparation(
              secondPublications.target, secondCollectorGeneration)
          .status,
      OutputPreparationPublicationStatus::UNCHANGED);

  // The new frame retains exact render-request qualification in the collector,
  // but it did not change any physical surface/target facts. Dispatching a
  // second native image-description preparation here would make the Wayland
  // compositor notify an output change for every frame and unnecessarily
  // revoke the active GUI resource. The Phase-8 equivalent-successor path
  // requalifies the existing physical output instead.
  ASSERT_EQ(platform->commands.size(), 1U);
  const auto logicalTarget =
      CTestRenderManagerFlushAccess::StoredRenderTargetPreparationPublication(manager);
  ASSERT_TRUE(logicalTarget);
  EXPECT_EQ(logicalTarget->identity.sequence, second.identity.sequence);
  EXPECT_EQ(logicalTarget->handle, second.handle);
  EXPECT_EQ(CTestRenderManagerFlushAccess::StoredRenderTargetSemanticGeneration(manager),
            firstSemanticGeneration);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     SurfaceAndRenderTargetFactsDispatchOneImmutableCommand)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8801);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));

  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  const auto publications = MakeStage4APublications(frame);
  EXPECT_EQ(manager.PublishOutputSurfacePreparation(
                publications.surface,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_TRUE(platform->commands.empty());
  EXPECT_EQ(manager.PublishVideoRenderTargetPreparation(
                publications.target,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);

  ASSERT_EQ(platform->commands.size(), 1U);
  const auto& command = platform->commands.front();
  EXPECT_TRUE(command.IsValid());
  EXPECT_EQ(command.qualificationMode,
            OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET);
  EXPECT_EQ(command.authorization.identity.sequence, frame.identity.sequence);
  EXPECT_EQ(command.authorization.handle, frame.handle);
  EXPECT_EQ(command.parameters.encoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(command.parameters.primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(command.parameters.transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(command.parameters.range, OutputColorRange::FULL);
  EXPECT_EQ(command.executionContextGeneration,
            publications.target.executionContextGeneration);
  EXPECT_EQ(command.collectorQualificationGeneration,
            CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager));
  EXPECT_NE(command.transitionGeneration, 0U);
  EXPECT_NE(command.requestGeneration, 0U);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     ProducerSnapshotBatchStartsExactHdrPreparationBeforeAdapterTupleIsComplete)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 88011);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));

  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  const auto producer = MakeStage6ProducerSnapshots();

  // This is the same joined surface/target/GUI producer batch used after an
  // owner render. The adapter tuple is intentionally incomplete because the
  // image-description resource has not yet been prepared.
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);

  ASSERT_EQ(platform->commands.size(), 1U);
  const auto& command = platform->commands.front();
  ASSERT_TRUE(command.IsValid());
  EXPECT_EQ(command.authorization.identity.epoch, frame.identity.epoch);
  EXPECT_EQ(command.authorization.identity.sequence, frame.identity.sequence);
  EXPECT_EQ(command.authorization.identity.timelineGeneration,
            frame.identity.timelineGeneration);
  EXPECT_EQ(command.authorization.handle, frame.handle);
  EXPECT_EQ(command.authorization.rendererGeneration, frame.colorPolicy.rendererGeneration);
  const auto outputAuthorization =
      CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(outputAuthorization);
  EXPECT_EQ(command.outputCommandMailboxGeneration, outputAuthorization->mailboxGeneration);
  EXPECT_EQ(command.qualificationMode,
            OutputImageDescriptionPreparationQualificationMode::PROCESSED_RENDER_TARGET);
  EXPECT_EQ(command.executionContextGeneration, producer.target.facts.executionContextGeneration);
  EXPECT_EQ(command.parameters.encoding, OutputSurfaceEncoding::PQ);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

  // Repeated owner collection and the next exact source do not duplicate the
  // same preparation request or let the old frame authorize a successor.
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  EXPECT_EQ(platform->commands.size(), 1U);

  auto nextFrame = CTestRenderManagerFlushAccess::MakeFrame(
      0, frame.identity.sequence + 1, 1.0 / 60.0, FS_NONE,
      CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), frame.colorPolicy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, nextFrame);
  CTestRenderManagerFlushAccess::PublishOutputPreparationProducerSnapshotsAfterRender(
      manager, frame, producer.surface, producer.target, producer.gui);
  EXPECT_EQ(platform->commands.size(), 1U);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     DirectHdrSignalDispatchesWithoutRenderTargetQualification)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  auto policy = AuthoritativeOutputPolicy(manager);
  policy.desiredOutput.outputSignal = {
      OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE,
      OutputMetadataEquivalence::PROVEN_SOURCE,
      {{}, VideoContentLightMetadata{1000, 400}}};
  ASSERT_EQ(policy.execution, ColorExecutionDisposition::DIRECT);
  ASSERT_EQ(policy.processing.path, ProcessingPath::DIRECT);

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 8805, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(VideoSourceClassification::HDR10), policy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  EXPECT_FALSE(
      CTestRenderManagerFlushAccess::StoredRenderTargetExecutionContextGeneration(manager));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager));
  const auto retainedCommand = CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager);
  ASSERT_TRUE(retainedCommand);
  EXPECT_EQ(retainedCommand->authorization.identity.epoch, frame.identity.epoch);
  EXPECT_EQ(retainedCommand->authorization.identity.sequence, frame.identity.sequence);
  EXPECT_EQ(retainedCommand->authorization.identity.timelineGeneration,
            frame.identity.timelineGeneration);
  EXPECT_EQ(retainedCommand->authorization.handle, frame.handle);
  EXPECT_EQ(retainedCommand->policy.desiredOutput.encoding, policy.desiredOutput.encoding);
  EXPECT_EQ(retainedCommand->policy.desiredOutput.mode, policy.desiredOutput.mode);
  EXPECT_EQ(retainedCommand->policy.rendererGeneration, policy.rendererGeneration);
  EXPECT_EQ(retainedCommand->policy.displayGeneration, policy.displayGeneration);
  EXPECT_EQ(retainedCommand->policy.settingsGeneration, policy.settingsGeneration);
  EXPECT_NE(retainedCommand->mailboxGeneration, 0U);
  EXPECT_NE(retainedCommand->qualificationGeneration, 0U);

  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  const auto publications = MakeStage4APublications(frame);
  ASSERT_EQ(
      manager
          .PublishOutputSurfacePreparation(
              publications.surface,
              CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
          .status,
      OutputPreparationPublicationStatus::PUBLISHED);

  ASSERT_EQ(platform->commands.size(), 1U);
  const auto& command = platform->commands.front();
  EXPECT_TRUE(command.IsValid());
  EXPECT_EQ(command.qualificationMode,
            OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL);
  EXPECT_EQ(command.executionContextGeneration, 0U);
  EXPECT_EQ(command.authorization.identity.epoch, frame.identity.epoch);
  EXPECT_EQ(command.authorization.identity.sequence, frame.identity.sequence);
  EXPECT_EQ(command.authorization.identity.timelineGeneration,
            frame.identity.timelineGeneration);
  EXPECT_EQ(command.authorization.handle, frame.handle);
  EXPECT_EQ(command.authorization.rendererGeneration, policy.rendererGeneration);
  EXPECT_EQ(command.authorization.displayGeneration, policy.displayGeneration);
  EXPECT_EQ(command.authorization.settingsGeneration, policy.settingsGeneration);
  EXPECT_NE(command.outputCommandMailboxGeneration, 0U);
  EXPECT_NE(command.transitionGeneration, 0U);
  EXPECT_NE(command.collectorQualificationGeneration, 0U);
  EXPECT_EQ(command.parameters.encoding, OutputSurfaceEncoding::PQ);
  EXPECT_EQ(command.parameters.primaries, OutputColorPrimaries::BT2020);
  EXPECT_EQ(command.parameters.transfer, OutputColorTransfer::PQ);
  EXPECT_EQ(command.parameters.range, OutputColorRange::FULL);
  EXPECT_TRUE(HasSameStaticHdrMetadata(command.parameters.staticMetadata,
                                       policy.desiredOutput.outputSignal.staticMetadata));

  auto readyPublication = publications.metadata;
  readyPublication.preparedResourceGeneration = 81;
  const OutputImageDescriptionPreparationEvent ready{
      OutputImageDescriptionPreparationEventKind::READY, command, 81,
      OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED};
  EXPECT_EQ(manager.CommitOutputImageDescriptionPreparation(ready, readyPublication).status,
            OutputImageDescriptionPreparationCommitStatus::PUBLISHED);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     DirectHdrSignalUsesStableOutputAuthorityAcrossFrameAdvance)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto policy = AuthoritativeOutputPolicy(manager);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 8806, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(VideoSourceClassification::HDR10), policy);
  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      2, 8807, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(VideoSourceClassification::HDR10), policy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, first);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, first, 1));

  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  CTestRenderManagerFlushAccess::SetCurrent(manager, second);
  const auto publications = MakeStage4APublications(second);
  ASSERT_EQ(
      manager
          .PublishOutputSurfacePreparation(
              publications.surface,
              CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
          .status,
      OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);
  EXPECT_EQ(platform->commands.front().authorization.identity.sequence, first.identity.sequence);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, second, 1));
  auto unavailableSurface = publications.surface;
  unavailableSurface.publicationGeneration++;
  unavailableSurface.availability = OutputPreparationAvailability::INCOMPLETE;
  ASSERT_EQ(
      manager
          .PublishOutputSurfacePreparation(
              unavailableSurface,
              CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
          .status,
      OutputPreparationPublicationStatus::PUBLISHED);
  EXPECT_EQ(platform->commands.size(), 1U);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     DirectHdrReadyRejectsChangedExactOutputCommand)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);
  const auto policy = AuthoritativeOutputPolicy(manager);
  const auto first = CTestRenderManagerFlushAccess::MakeFrame(
      1, 8808, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(VideoSourceClassification::HDR10), policy);
  const auto second = CTestRenderManagerFlushAccess::MakeFrame(
      2, 8809, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(VideoSourceClassification::HDR10), policy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, first);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, first, 1));

  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  const auto publications = MakeStage4APublications(first);
  ASSERT_EQ(
      manager
          .PublishOutputSurfacePreparation(
              publications.surface,
              CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
          .status,
      OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);
  const auto staleCommand = platform->commands.front();
  ASSERT_EQ(staleCommand.qualificationMode,
            OutputImageDescriptionPreparationQualificationMode::DIRECT_OUTPUT_SIGNAL);

  CTestRenderManagerFlushAccess::SetCurrent(manager, second);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, second, 1));
  auto publication = publications.metadata;
  publication.preparedResourceGeneration = 80;
  OutputImageDescriptionPreparationEvent event{
      OutputImageDescriptionPreparationEventKind::READY, staleCommand, 80,
      OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED};
  EXPECT_EQ(manager.CommitOutputImageDescriptionPreparation(event, publication).status,
            OutputImageDescriptionPreparationCommitStatus::REVOKED);

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     CurrentReadyEventCommitsAtomicallyAndPromotesExactResource)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8802);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);

  const auto publications = MakeStage4APublications(frame);
  ASSERT_EQ(manager.PublishOutputSurfacePreparation(
                publications.surface,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(manager.PublishVideoRenderTargetPreparation(
                publications.target,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);

  auto publication = publications.metadata;
  publication.publicationGeneration = 1;
  publication.preparedResourceGeneration = 77;
  OutputImageDescriptionPreparationEvent event{
      OutputImageDescriptionPreparationEventKind::READY,
      platform->commands.front(),
      77,
      OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED};
  const auto committed = manager.CommitOutputImageDescriptionPreparation(event, publication);
  EXPECT_EQ(committed.status, OutputImageDescriptionPreparationCommitStatus::PUBLISHED);

  ASSERT_EQ(manager.PublishGuiCompositePreparation(
                publications.gui,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->metadata.preparedResourceGeneration, 77U);
  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     InitialCompleteAdapterTuplePreservesFirstHdrActivationAuthorization)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 88020);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  CTestRenderManagerFlushAccess::DrainOutputShadow(manager);
  const auto firstAuthorization = CTestRenderManagerFlushAccess::ShadowAuthorization(manager);
  ASSERT_TRUE(firstAuthorization);

  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  const auto publications = MakeStage4APublications(frame);
  ASSERT_EQ(manager.PublishOutputSurfacePreparation(
                publications.surface,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(manager.PublishVideoRenderTargetPreparation(
                publications.target,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);

  auto metadata = publications.metadata;
  metadata.preparedResourceGeneration = 770;
  ASSERT_EQ(manager.CommitOutputImageDescriptionPreparation(
                {OutputImageDescriptionPreparationEventKind::READY, platform->commands.front(),
                 770, OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED},
                metadata)
                .status,
            OutputImageDescriptionPreparationCommitStatus::PUBLISHED);

  // Completing the first metadata resource makes the first adapter tuple
  // possible once the GUI facts arrive. It establishes output facts; it does
  // not replace an existing tuple and therefore must not revoke the exact
  // authorization that will drive the first native HDR activation.
  ASSERT_EQ(manager.PublishGuiCompositePreparation(
                publications.gui,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);

  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->metadata.preparedResourceGeneration, 770U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager), 1U);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputShadowPendingCount(manager), 0U);

  const auto retainedAuthorization = CTestRenderManagerFlushAccess::ShadowAuthorization(manager);
  ASSERT_TRUE(retainedAuthorization);
  EXPECT_EQ(retainedAuthorization->owner, firstAuthorization->owner);
  EXPECT_EQ(retainedAuthorization->identity.epoch, firstAuthorization->identity.epoch);
  EXPECT_EQ(retainedAuthorization->identity.sequence, firstAuthorization->identity.sequence);
  EXPECT_EQ(retainedAuthorization->identity.timelineGeneration,
            firstAuthorization->identity.timelineGeneration);
  EXPECT_EQ(retainedAuthorization->handle, firstAuthorization->handle);
  EXPECT_EQ(retainedAuthorization->rendererGeneration, firstAuthorization->rendererGeneration);
  EXPECT_EQ(retainedAuthorization->displayGeneration, firstAuthorization->displayGeneration);
  EXPECT_EQ(retainedAuthorization->settingsGeneration, firstAuthorization->settingsGeneration);
  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputShadow, HdrGuiBootstrapPrecedesCompleteAdapterPreparation)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  CTestRenderManagerFlushAccess::ConfigurePool(manager, 4);

  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;
  const auto published = CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);
  ASSERT_TRUE(published.hasOutputEnvironment);

  auto policy = CTestRenderManagerFlushAccess::QualifiedOutputPolicy();
  policy.rendererGeneration = published.renderer.generation;
  policy.displayGeneration = published.display.generation;
  policy.settingsGeneration = published.settings.generation;
  policy.outputEnvironment = published.outputEnvironment;

  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(
      1, 88020, 0.0, FS_NONE, CTestRenderManagerFlushAccess::BobMethod(),
      CRenderManager::PresentationRequestType::NORMAL,
      CTestRenderManagerFlushAccess::SourceState(), policy);
  CTestRenderManagerFlushAccess::SetCurrent(manager, frame);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));

  const auto command = CTestRenderManagerFlushAccess::OutputAuthorization(manager, frame, 1);
  ASSERT_TRUE(command);
  EXPECT_FALSE(command->preparation);
  ASSERT_TRUE(command->guiPreparation);
  EXPECT_TRUE(command->RequiresGuiParticipant());
  EXPECT_EQ(command->guiPreparation->contract.encoding, GuiCompositeEncoding::SDR_IN_PQ);
  EXPECT_EQ(command->guiPreparation->contract.range, OutputColorRange::FULL);
  EXPECT_FLOAT_EQ(command->guiPreparation->contract.sdrReferenceWhiteNits, 203.0F);
  EXPECT_EQ(command->guiPreparation->authorization.handle, frame.handle);
}

TEST(TestRenderManagerOutputShadow,
     CanonicalIdleSdrCompletionTransfersOutOfPlayerShadowAndRemainsExact)
{
  using namespace KODI::VIDEO;

  CDVDClock clock;
  CRenderManager manager(clock, nullptr);

  VideoColorPolicySnapshots snapshots;
  snapshots.hasOutputEnvironment = true;
  snapshots.outputEnvironment.displayQuery.status = DisplayCapabilityQueryStatus::AVAILABLE;
  snapshots.outputEnvironment.rangeStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.range = OutputColorRange::FULL;
  snapshots.outputEnvironment.guiReferenceWhiteStatus = OutputEnvironmentFactStatus::AVAILABLE;
  snapshots.outputEnvironment.guiReferenceWhiteNits = 203.0F;
  snapshots.outputEnvironment.guiReferenceWhiteProvenance =
      GuiReferenceWhiteProvenance::USER_POLICY;
  const auto published = CTestRenderManagerFlushAccess::PublishColorSnapshots(manager, snapshots);
  EXPECT_TRUE(published.hasOutputEnvironment);
  EXPECT_TRUE(published.outputEnvironment.HasAuthoritativeGuiFacts());

  const auto command = CTestRenderManagerFlushAccess::IdleSdrAuthorization(manager);
  ASSERT_TRUE(command);
  EXPECT_EQ(command->authorization.owner, OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  EXPECT_FALSE(command->authorization.identity.IsValid());
  EXPECT_TRUE(command->authorization.handle.IsReservedPresentation());
  EXPECT_EQ(command->authorization.rendererGeneration, published.renderer.generation);
  EXPECT_EQ(command->authorization.displayGeneration, published.display.generation);
  EXPECT_EQ(command->authorization.settingsGeneration, published.settings.generation);
  EXPECT_EQ(command->policy.desiredOutput.encoding, OutputEncoding::SDR_BT709);
  EXPECT_EQ(command->policy.desiredOutput.mode, VideoOutputMode::SDR);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputCommand(manager, *command));
  const auto pending = CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(pending);
  EXPECT_TRUE(pending->IsTransportValid());
  EXPECT_EQ(pending->authorization.owner, OutputAuthorizationOwner::SYSTEM_NEUTRAL);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));

  SystemNeutralOutputCompletionLedger ledger;
  ASSERT_EQ(ledger.Prepare(*pending), SystemNeutralOutputCompletionLedgerResult::PREPARED);
  ASSERT_EQ(ledger.Accept(*pending), SystemNeutralOutputCompletionLedgerResult::ACCEPTED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::TransferIdleSdr(manager, *pending),
            CurrentOutputMailboxResult::TRANSFERRED_TO_PLATFORM);
  EXPECT_EQ(CTestRenderManagerFlushAccess::OutputAuthorizationPendingCount(manager), 0U);

  // Physical terminal evidence is recorded by the long-lived ledger. It does not mutate the
  // dying player's local shadow into current-output truth.
  EXPECT_EQ(ledger.Complete(*pending, false),
            SystemNeutralOutputCompletionLedgerResult::COMPLETED_FAILURE);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));

  // A replacement command is independent and exact. A late result for the failed command
  // cannot complete it.
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputCommand(manager, *command));
  const auto successor = CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(successor);
  EXPECT_GT(successor->mailboxGeneration, pending->mailboxGeneration);
  ASSERT_EQ(ledger.Prepare(*successor), SystemNeutralOutputCompletionLedgerResult::PREPARED);
  ASSERT_EQ(ledger.Accept(*successor), SystemNeutralOutputCompletionLedgerResult::ACCEPTED);
  EXPECT_EQ(CTestRenderManagerFlushAccess::TransferIdleSdr(manager, *successor),
            CurrentOutputMailboxResult::TRANSFERRED_TO_PLATFORM);
  EXPECT_EQ(ledger.Complete(*pending, true), SystemNeutralOutputCompletionLedgerResult::STALE);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));

  EXPECT_EQ(ledger.Complete(*successor, true),
            SystemNeutralOutputCompletionLedgerResult::COMPLETED_SUCCESS);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::ShadowCurrentCommand(manager));
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     ReadyGuiResourceRequalifiesOutputTupleWithoutAdapterRevocation)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 88021);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);

  const auto publications = MakeStage4APublications(frame);
  ASSERT_EQ(manager.PublishOutputSurfacePreparation(
                publications.surface,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(manager.PublishVideoRenderTargetPreparation(
                publications.target,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);

  auto metadata = publications.metadata;
  metadata.preparedResourceGeneration = 771;
  ASSERT_EQ(manager.CommitOutputImageDescriptionPreparation(
                {OutputImageDescriptionPreparationEventKind::READY, platform->commands.front(),
                 771, OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED},
                metadata)
                .status,
            OutputImageDescriptionPreparationCommitStatus::PUBLISHED);
  ASSERT_EQ(manager.PublishGuiCompositePreparation(
                publications.gui,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);

  // The first complete adapter tuple establishes the initial physical output
  // facts without revoking this exact first authorization. Rebuild the
  // preparation command only to model a later READY GUI publication.
  manager.SetOutputImageDescriptionPreparationPlatform(platform);
  ASSERT_FALSE(platform->commands.empty());
  const auto beforeReady = platform->commands.back();
  const size_t commandCountBeforeReady = platform->commands.size();
  ASSERT_EQ(beforeReady.guiPreparedResourceGeneration, 0U);
  const auto authorizationBeforeReady =
      CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(authorizationBeforeReady);

  auto readyGui = publications.gui;
  readyGui.publicationGeneration = 2;
  readyGui.preparedResourceGeneration = 991;
  ASSERT_EQ(manager.PublishGuiCompositePreparation(
                readyGui,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::UNCHANGED);

  // A READY GUI bundle changes the active-output tuple, not the physical
  // adapter/output relationship. It must therefore route through the existing
  // equivalent-successor preparation command without OUTPUT_ADAPTER_CHANGE.
  const auto authorizationAfterReady =
      CTestRenderManagerFlushAccess::LatestOutputAuthorizationCommand(manager);
  ASSERT_TRUE(authorizationAfterReady);
  EXPECT_EQ(authorizationAfterReady->mailboxGeneration,
            authorizationBeforeReady->mailboxGeneration);
  const auto accepted = CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager);
  ASSERT_TRUE(accepted);
  EXPECT_EQ(accepted->gui.preparedResourceGeneration, 991U);
  ASSERT_EQ(platform->commands.size(), commandCountBeforeReady + 1);
  const auto& readyCommand = platform->commands.back();
  EXPECT_EQ(readyCommand.guiPreparedResourceGeneration, 991U);
  EXPECT_TRUE(HasSameOutputImageDescriptionPhysicalPreparation(beforeReady, readyCommand));
  EXPECT_FALSE(HasSameOutputImageDescriptionPreparationIntent(beforeReady, readyCommand));

  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     RevocationBetweenSubmissionAndReadyLeavesCollectorUnchanged)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8803);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);

  const auto publications = MakeStage4APublications(frame);
  ASSERT_EQ(manager.PublishOutputSurfacePreparation(
                publications.surface,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(manager.PublishVideoRenderTargetPreparation(
                publications.target,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);
  const auto oldCommand = platform->commands.front();

  const auto revoked = CTestRenderManagerFlushAccess::RevokeOutputPreparationCollector(
      manager,
      {VideoAuthorityRevocationEvent::TIMELINE_INVALIDATION,
       VideoAuthorityRevocationScope::PRESENTATION |
           VideoAuthorityRevocationScope::CURRENT_OUTPUT |
           VideoAuthorityRevocationScope::OUTPUT_SHADOW |
           VideoAuthorityRevocationScope::PLATFORM_PREPARATION},
      oldCommand.collectorQualificationGeneration);
  EXPECT_EQ(revoked.outcome,
            VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED);
  EXPECT_EQ(revoked.obligation,
            VideoAuthorityTargetObligation::LOGICAL_AUTHORITY);

  auto publication = publications.metadata;
  publication.preparedResourceGeneration = 78;
  OutputImageDescriptionPreparationEvent event{
      OutputImageDescriptionPreparationEventKind::READY,
      oldCommand,
      78,
      OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED};
  const auto committed = manager.CommitOutputImageDescriptionPreparation(event, publication);
  EXPECT_EQ(committed.status,
            OutputImageDescriptionPreparationCommitStatus::STALE_QUALIFICATION);
  EXPECT_EQ(CTestRenderManagerFlushAccess::StoredOutputPreparationComponents(manager), 0U);
  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerOutputImageDescriptionPreparation,
     FailedEventPublishesUnsupportedWithoutResourceGeneration)
{
  using namespace KODI::VIDEO;
  CDVDClock clock;
  clock.SetTimelineGeneration(1);
  CRenderManager manager(clock, nullptr);
  const auto frame = ConfigureStage4ACurrent(manager, 8804);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::PublishOutputAuthorization(manager, frame, 1));
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  manager.SetOutputImageDescriptionPreparationPlatform(platform);

  const auto publications = MakeStage4APublications(frame);
  ASSERT_EQ(manager.PublishOutputSurfacePreparation(
                publications.surface,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(manager.PublishVideoRenderTargetPreparation(
                publications.target,
                CTestRenderManagerFlushAccess::OutputPreparationCollectorGeneration(manager))
                .status,
            OutputPreparationPublicationStatus::PUBLISHED);
  ASSERT_EQ(platform->commands.size(), 1U);

  auto publication = publications.metadata;
  publication.availability = OutputPreparationAvailability::UNSUPPORTED;
  publication.preparedResourceGeneration = 0;
  OutputImageDescriptionPreparationEvent event{
      OutputImageDescriptionPreparationEventKind::FAILED,
      platform->commands.front(),
      79,
      OutputImageDescriptionPreparationFailureDisposition::CLEANUP_REQUIRED};
  const auto committed = manager.CommitOutputImageDescriptionPreparation(event, publication);
  EXPECT_EQ(committed.status, OutputImageDescriptionPreparationCommitStatus::PUBLISHED);
  EXPECT_FALSE(CTestRenderManagerFlushAccess::AcceptedOutputPreparation(manager));
  manager.SetOutputImageDescriptionPreparationPlatform({});
}

TEST(TestRenderManagerLiveness, PendingReleaseRecordsExactPollWithoutManufacturingProgress)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 9001);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);
  const auto origin = std::chrono::steady_clock::time_point{} + 1s;
  CTestRenderManagerFlushAccess::SetRetirementLivenessTimes(manager, frame.handle, origin, origin,
                                                             origin);
  const CRenderManager::RetirementLivenessThresholds thresholds{10ms, 20ms, 30ms};

  const auto initial = CTestRenderManagerFlushAccess::RetirementLiveness(manager, origin + 5ms,
                                                                           thresholds);
  ASSERT_EQ(initial.retiring.size(), 1U);
  EXPECT_EQ(initial.retiring.front().progressSequence, 1U);
  EXPECT_EQ(initial.retiring.front().releasePollCount, 0U);
  EXPECT_EQ(initial.retiring.front().escalation,
            CRenderManager::RetirementLivenessEscalation::NORMAL);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::RecordReleasePoll(
      manager, frame, RendererReleaseStatus::PENDING, origin + 15ms));
  const auto afterPoll = CTestRenderManagerFlushAccess::RetirementLiveness(manager, origin + 25ms,
                                                                             thresholds);
  ASSERT_EQ(afterPoll.retiring.size(), 1U);
  EXPECT_EQ(afterPoll.retiring.front().releasePollCount, 1U);
  EXPECT_EQ(afterPoll.retiring.front().progressSequence, 1U);
  EXPECT_TRUE(afterPoll.retiring.front().hasReleaseStatus);
  EXPECT_EQ(afterPoll.retiring.front().lastReleaseStatus, RendererReleaseStatus::PENDING);
  EXPECT_EQ(afterPoll.retiring.front().escalation,
            CRenderManager::RetirementLivenessEscalation::STARVATION_RISK);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerLiveness, PredecessorProgressDoesNotRefreshSuccessorLiveness)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  const auto predecessor = CTestRenderManagerFlushAccess::MakeFrame(1, 9002);
  CTestRenderManagerFlushAccess::SetRetiring(manager, predecessor);
  const auto origin = std::chrono::steady_clock::time_point{} + 1s;
  CTestRenderManagerFlushAccess::SetRetirementLivenessTimes(manager, predecessor.handle, origin,
                                                             origin, origin);
  // Reuse the physical slot for the successor lifetime. The stale predecessor
  // poll must fail its exact handle/identity validation and cannot update the
  // successor's liveness evidence.
  const auto successor = CTestRenderManagerFlushAccess::MakeFrame(1, 9003);
  CTestRenderManagerFlushAccess::SetRetiring(manager, successor);
  CTestRenderManagerFlushAccess::SetRetirementLivenessTimes(manager, successor.handle,
                                                             origin + 5ms, origin + 5ms,
                                                             origin + 5ms);
  const CRenderManager::RetirementLivenessThresholds thresholds{10ms, 20ms, 30ms};

  EXPECT_FALSE(CTestRenderManagerFlushAccess::RecordReleasePoll(
      manager, predecessor, RendererReleaseStatus::PENDING, origin + 20ms));

  const auto health = CTestRenderManagerFlushAccess::RetirementLiveness(manager, origin + 40ms,
                                                                          thresholds);
  ASSERT_EQ(health.retiring.size(), 1U);
  const auto& successorRecord = health.retiring.front();
  EXPECT_EQ(successorRecord.handle, successor.handle);
  EXPECT_EQ(successorRecord.releasePollCount, 0U);
  EXPECT_EQ(successorRecord.progressSequence, 1U);
}

TEST(TestRenderManagerLiveness, TerminalBackendFaultIsVisibleWithoutPhysicalRelease)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 9004);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);
  const auto origin = std::chrono::steady_clock::time_point{} + 1s;
  CTestRenderManagerFlushAccess::SetRetirementLivenessTimes(manager, frame.handle, origin, origin,
                                                             origin);
  ASSERT_TRUE(CTestRenderManagerFlushAccess::RecordReleasePoll(
      manager, frame, RendererReleaseStatus::SYNC_ERROR, origin + 1ms));

  const auto health = CTestRenderManagerFlushAccess::RetirementLiveness(
      manager, origin + 2ms, {10ms, 20ms, 30ms});
  ASSERT_EQ(health.retiring.size(), 1U);
  EXPECT_EQ(health.retiring.front().escalation,
            CRenderManager::RetirementLivenessEscalation::TERMINAL_FAULT);
  EXPECT_TRUE(CTestRenderManagerFlushAccess::IsRetiring(manager, frame.handle));
}

TEST(TestRenderManagerLiveness, ExactPhysicalCompletionIsTerminalAndDoesNotLeaveAsyncLiveness)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  const auto frame = CTestRenderManagerFlushAccess::MakeFrame(1, 9005);
  CTestRenderManagerFlushAccess::SetRetiring(manager, frame);

  ASSERT_TRUE(CTestRenderManagerFlushAccess::CompleteRetirement(manager, frame));

  const auto health = CTestRenderManagerFlushAccess::RetirementLiveness(
      manager, std::chrono::steady_clock::now(), {10ms, 20ms, 30ms});
  EXPECT_TRUE(health.retiring.empty());
  EXPECT_EQ(health.completionSequence, 1U);
  EXPECT_TRUE(health.hasExactCompletion);
  EXPECT_EQ(health.lastExactCompletionStatus, RendererReleaseStatus::RELEASED);
  EXPECT_EQ(health.freeSlotCount, 1U);
}

TEST(TestRenderManagerLiveness, PreparationHealthIsReadOnlyForwardedFromPlatform)
{
  CDVDClock clock;
  CRenderManager manager(clock, nullptr);
  auto platform = std::make_shared<CRecordingOutputImageDescriptionPreparationPlatform>();
  platform->liveness.pendingCallbackCount = 3;
  platform->liveness.dispatcherProgressSequence = 7;
  manager.SetOutputImageDescriptionPreparationPlatform(platform);

  const auto snapshot = manager.GetOutputImageDescriptionPreparationLivenessSnapshot(
      std::chrono::steady_clock::now(), {10ms, 20ms});
  EXPECT_EQ(snapshot.pendingCallbackCount, 3U);
  EXPECT_EQ(snapshot.dispatcherProgressSequence, 7U);
  EXPECT_TRUE(snapshot.operations.empty());
  manager.SetOutputImageDescriptionPreparationPlatform({});
}


namespace
{

RendererFallbackPolicyInput MakeFallbackPolicyInput(
    RendererRouteFailureReason routeFailure,
    RendererRealizationRouteKind routeKind,
    RendererRealizationResourceRole resourceRole,
    KODI::VIDEO::VideoSourceLayoutKind sourceLayoutKind,
    KODI::VIDEO::QualifiedVideoResourceRequirement requirement)
{
  return {
      routeFailure,
      routeKind,
      resourceRole,
      sourceLayoutKind,
      requirement};
}

struct RendererFallbackPolicyCase
{
  RendererRouteFailureReason routeFailure;
  RendererRealizationRouteKind routeKind;
  RendererRealizationResourceRole resourceRole;
  KODI::VIDEO::VideoSourceLayoutKind sourceLayoutKind;
  KODI::VIDEO::QualifiedVideoResourceRequirement requirement;
  RendererFallbackPolicyAction expected;
};

constexpr std::array<RendererRouteFailureReason, 6>
    PERMANENT_PATH_FAILURES{
        RendererRouteFailureReason::IMPORT_ROUTE_UNAVAILABLE,
        RendererRouteFailureReason::PRODUCER_RESOURCE_UNSUPPORTED,
        RendererRouteFailureReason::TRANSPORT_FAILED,
        RendererRouteFailureReason::INTEROPERABILITY_UNAVAILABLE,
        RendererRouteFailureReason::BACKEND_RESOURCE_UNSUPPORTED,
        RendererRouteFailureReason::BACKEND_REALIZATION_FAILED};

} // namespace

TEST(TestRendererFallbackPolicy,
     EveryCurrentRouteFailureHasDeterministicSoftwarePrimaryAction)
{
  using Action = RendererFallbackPolicyAction;
  using Failure = RendererRouteFailureReason;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  constexpr std::array<RendererFallbackPolicyCase, 12> cases{{
      {Failure::NONE,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::FAIL_CLOSED},

      {Failure::IMPORT_ROUTE_UNAVAILABLE,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::PRODUCER_RESOURCE_UNSUPPORTED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::FAIL_CLOSED},

      {Failure::PRODUCER_READINESS_FAILED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::RETRY_CURRENT_ROUTE},

      {Failure::TRANSPORT_FAILED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::FAIL_CLOSED},

      {Failure::INTEROPERABILITY_UNAVAILABLE,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::BACKEND_UNAVAILABLE,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::BACKEND_RESOURCE_UNSUPPORTED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::BACKEND_REALIZATION_FAILED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::EXECUTION_REVOKED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::NO_ACTION},

      {Failure::TRANSIENT_UNAVAILABLE,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::RETRY_CURRENT_ROUTE},

      {Failure::INTERNAL_ERROR,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::FAIL_CLOSED},
  }};

  for (const auto& testCase : cases)
  {
    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                testCase.routeFailure,
                testCase.routeKind,
                testCase.resourceRole,
                testCase.sourceLayoutKind,
                testCase.requirement)),
        testCase.expected);
  }
}

TEST(TestRendererFallbackPolicy,
     InvalidCoreEvidenceFailsClosedBeforeFallback)
{
  using Action = RendererFallbackPolicyAction;
  using Failure = RendererRouteFailureReason;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  constexpr std::array<RendererFallbackPolicyCase, 5> cases{{
      {Failure::NONE,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::PRIMARY,
       Layout::HARDWARE_PLANES,
       Requirement::REQUIRED,
       Action::FAIL_CLOSED},

      {Failure::TRANSPORT_FAILED,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::NONE,
       Layout::HARDWARE_PLANES,
       Requirement::REQUIRED,
       Action::FAIL_CLOSED},

      {Failure::TRANSPORT_FAILED,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::PRIMARY,
       Layout::HARDWARE_PLANES,
       Requirement::NONE,
       Action::FAIL_CLOSED},

      {Failure::TRANSPORT_FAILED,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::PRIMARY,
       Layout::HARDWARE_PLANES,
       Requirement::OPTIONAL,
       Action::FAIL_CLOSED},

      {Failure::INTERNAL_ERROR,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::AUXILIARY,
       Layout::HARDWARE_PLANES,
       Requirement::NONE,
       Action::FAIL_CLOSED},
  }};

  for (const auto& testCase : cases)
  {
    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                testCase.routeFailure,
                testCase.routeKind,
                testCase.resourceRole,
                testCase.sourceLayoutKind,
                testCase.requirement)),
        testCase.expected);
  }
}

TEST(TestRendererFallbackPolicy,
     UnneededAuxiliaryResourceDoesNotDriveFallback)
{
  using Action = RendererFallbackPolicyAction;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  EXPECT_EQ(
      ClassifyRendererFallbackPolicy(
          MakeFallbackPolicyInput(
              RendererRouteFailureReason::TRANSPORT_FAILED,
              RendererRealizationRouteKind::EXTERNAL_RESOURCE,
              RendererRealizationResourceRole::AUXILIARY,
              Layout::HARDWARE_PLANES,
              Requirement::NONE)),
      Action::NO_ACTION);
}

TEST(TestRendererFallbackPolicy,
     RecoverableClassesPrecedePermanentResourceDisposition)
{
  using Action = RendererFallbackPolicyAction;
  using Failure = RendererRouteFailureReason;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  constexpr std::array<RendererFallbackPolicyCase, 6> cases{{
      {Failure::TRANSIENT_UNAVAILABLE,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::AUXILIARY,
       Layout::HARDWARE_PLANES,
       Requirement::OPTIONAL,
       Action::RETRY_CURRENT_ROUTE},

      {Failure::TRANSIENT_UNAVAILABLE,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::AUXILIARY,
       Layout::HARDWARE_PLANES,
       Requirement::REQUIRED,
       Action::RETRY_CURRENT_ROUTE},

      {Failure::PRODUCER_READINESS_FAILED,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::AUXILIARY,
       Layout::HARDWARE_PLANES,
       Requirement::REQUIRED,
       Action::RETRY_CURRENT_ROUTE},

      {Failure::BACKEND_UNAVAILABLE,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::AUXILIARY,
       Layout::HARDWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::EXECUTION_REVOKED,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::AUXILIARY,
       Layout::HARDWARE_PLANES,
       Requirement::REQUIRED,
       Action::NO_ACTION},

      {Failure::INTERNAL_ERROR,
       RendererRealizationRouteKind::EXTERNAL_RESOURCE,
       RendererRealizationResourceRole::AUXILIARY,
       Layout::HARDWARE_PLANES,
       Requirement::OPTIONAL,
       Action::FAIL_CLOSED},
  }};

  for (const auto& testCase : cases)
  {
    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                testCase.routeFailure,
                testCase.routeKind,
                testCase.resourceRole,
                testCase.sourceLayoutKind,
                testCase.requirement)),
        testCase.expected);
  }
}

TEST(TestRendererFallbackPolicy,
     AuxiliaryPermanentFailurePreservesRequirementSemantics)
{
  using Action = RendererFallbackPolicyAction;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  for (const auto failure : PERMANENT_PATH_FAILURES)
  {
    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                failure,
                RendererRealizationRouteKind::EXTERNAL_RESOURCE,
                RendererRealizationResourceRole::AUXILIARY,
                Layout::HARDWARE_PLANES,
                Requirement::OPTIONAL)),
        Action::CONTINUE_WITHOUT_OPTIONAL_AUXILIARY);

    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                failure,
                RendererRealizationRouteKind::EXTERNAL_RESOURCE,
                RendererRealizationResourceRole::AUXILIARY,
                Layout::HARDWARE_PLANES,
                Requirement::REQUIRED)),
        Action::REQUIRED_RESOURCE_UNAVAILABLE);
  }
}

TEST(TestRendererFallbackPolicy,
     HardwareExternalPermanentFailureRequestsLowerDecodeResource)
{
  using Action = RendererFallbackPolicyAction;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  for (const auto failure : PERMANENT_PATH_FAILURES)
  {
    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                failure,
                RendererRealizationRouteKind::EXTERNAL_RESOURCE,
                RendererRealizationResourceRole::PRIMARY,
                Layout::HARDWARE_PLANES,
                Requirement::REQUIRED)),
        Action::REQUEST_LOWER_DECODE_RESOURCE);

    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                failure,
                RendererRealizationRouteKind::EXTERNAL_RESOURCE,
                RendererRealizationResourceRole::PRIMARY,
                Layout::PLATFORM_OPAQUE,
                Requirement::REQUIRED)),
        Action::REQUEST_LOWER_DECODE_RESOURCE);
  }
}

TEST(TestRendererFallbackPolicy,
     NoRouteRequestsLowerDecodeOnlyForImportUnavailability)
{
  using Action = RendererFallbackPolicyAction;
  using Failure = RendererRouteFailureReason;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  EXPECT_EQ(
      ClassifyRendererFallbackPolicy(
          MakeFallbackPolicyInput(
              Failure::IMPORT_ROUTE_UNAVAILABLE,
              RendererRealizationRouteKind::NONE,
              RendererRealizationResourceRole::PRIMARY,
              Layout::HARDWARE_PLANES,
              Requirement::REQUIRED)),
      Action::REQUEST_LOWER_DECODE_RESOURCE);

  constexpr std::array<Failure, 5> remaining{{
      Failure::PRODUCER_RESOURCE_UNSUPPORTED,
      Failure::TRANSPORT_FAILED,
      Failure::INTEROPERABILITY_UNAVAILABLE,
      Failure::BACKEND_RESOURCE_UNSUPPORTED,
      Failure::BACKEND_REALIZATION_FAILED,
  }};

  for (const auto failure : remaining)
  {
    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                failure,
                RendererRealizationRouteKind::NONE,
                RendererRealizationResourceRole::PRIMARY,
                Layout::HARDWARE_PLANES,
                Requirement::REQUIRED)),
        Action::FAIL_CLOSED);
  }
}

TEST(TestRendererFallbackPolicy,
     HostPlanesNeverRequestLowerDecodeForHardwareSource)
{
  using Action = RendererFallbackPolicyAction;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  for (const auto failure : PERMANENT_PATH_FAILURES)
  {
    const auto hardware =
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                failure,
                RendererRealizationRouteKind::HOST_PLANES,
                RendererRealizationResourceRole::PRIMARY,
                Layout::HARDWARE_PLANES,
                Requirement::REQUIRED));

    const auto opaque =
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                failure,
                RendererRealizationRouteKind::HOST_PLANES,
                RendererRealizationResourceRole::PRIMARY,
                Layout::PLATFORM_OPAQUE,
                Requirement::REQUIRED));

    EXPECT_EQ(hardware, Action::FAIL_CLOSED);
    EXPECT_EQ(opaque, Action::FAIL_CLOSED);

    EXPECT_NE(
        hardware,
        Action::REQUEST_LOWER_DECODE_RESOURCE);

    EXPECT_NE(
        opaque,
        Action::REQUEST_LOWER_DECODE_RESOURCE);
  }
}

TEST(TestRendererFallbackPolicy,
     SoftwarePermanentFailuresNeverRequestLowerDecodeResource)
{
  using Action = RendererFallbackPolicyAction;
  using Failure = RendererRouteFailureReason;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  constexpr std::array<RendererFallbackPolicyCase, 6> cases{{
      {Failure::IMPORT_ROUTE_UNAVAILABLE,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::PRODUCER_RESOURCE_UNSUPPORTED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::FAIL_CLOSED},

      {Failure::TRANSPORT_FAILED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::FAIL_CLOSED},

      {Failure::INTEROPERABILITY_UNAVAILABLE,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::BACKEND_RESOURCE_UNSUPPORTED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},

      {Failure::BACKEND_REALIZATION_FAILED,
       RendererRealizationRouteKind::HOST_PLANES,
       RendererRealizationResourceRole::PRIMARY,
       Layout::SOFTWARE_PLANES,
       Requirement::REQUIRED,
       Action::REQUALIFY_BACKEND},
  }};

  for (const auto& testCase : cases)
  {
    const auto action =
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                testCase.routeFailure,
                testCase.routeKind,
                testCase.resourceRole,
                testCase.sourceLayoutKind,
                testCase.requirement));

    EXPECT_EQ(action, testCase.expected);

    EXPECT_NE(
        action,
        Action::REQUEST_LOWER_DECODE_RESOURCE);
  }
}

TEST(TestRendererFallbackPolicy,
     UnknownSourceFailsClosedForPermanentPathFailures)
{
  using Action = RendererFallbackPolicyAction;
  using Layout = KODI::VIDEO::VideoSourceLayoutKind;
  using Requirement =
      KODI::VIDEO::QualifiedVideoResourceRequirement;

  for (const auto failure : PERMANENT_PATH_FAILURES)
  {
    EXPECT_EQ(
        ClassifyRendererFallbackPolicy(
            MakeFallbackPolicyInput(
                failure,
                RendererRealizationRouteKind::EXTERNAL_RESOURCE,
                RendererRealizationResourceRole::PRIMARY,
                Layout::UNKNOWN,
                Requirement::REQUIRED)),
        Action::FAIL_CLOSED);
  }
}
