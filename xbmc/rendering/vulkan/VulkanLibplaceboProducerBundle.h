/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "utils/FlightRecorder.h"
#include "VulkanLibplaceboBackend.h"
#include "VulkanGuiTargetPool.h"
#include "VulkanOutputTargetPool.h"
#include "VulkanOutputTransformContract.h"
#include "VulkanWaylandPresentationTarget.h"
#include "VulkanLibplaceboRenderTargetProvider.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboCompletion.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboIsolatedTargetPool.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboRenderExecutor.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboResourcePreparationOwner.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFELCapability.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboCompletionProvider.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VulkanLibplaceboRenderExecution.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/VideoPresentationGeometry.h"
#include "cores/VideoPlayer/VideoSignalEnvelopePolicy.h"
#include "rendering/vulkan/VulkanCompletedVideoTargetPublication.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <vector>

class CRenderManager;
#include <string>

namespace KODI::RENDERING::VULKAN
{
struct VulkanLibplaceboProducerBundleRequest
{
  VulkanDevice* device{};
  VulkanCompletionAuthority* completion{};
  uint32_t completionCapacity{8};
  // Three targets give RenderManager past + current + queued slots, so an output that completes
  // up to one frame late is still presentable through the bounded PRESENT_PAST retention
  // (SCHEDULER_RETAINED_NEAR_DUE or SCHEDULER_RETAINED_OUTPUT_PENDING). With two, a GPU whose
  // per-frame render time exceeds the frame period never produces an eligible output and first
  // presentation stalls.
  uint32_t targetPoolCapacity{3};
  KODI::VIDEO::LIBPLACEBO::LibplaceboRendererApi rendererApi{};
  VulkanLibplaceboApi backendApi{};
  VulkanCompletionApi completionApi{};
  KODI::VIDEO::LIBPLACEBO::VulkanLibplaceboCompletionApi completionProviderApi{};
  VulkanLibplaceboRenderTargetApi targetApi{};
  KODI::VIDEO::LIBPLACEBO::VulkanLibplaceboRenderExecutionNativeApi executionApi{};
};

enum class VulkanLibplaceboProducerBundleStatus
{
  SUCCESS,
  INVALID_DEVICE,
  BACKEND_FAILED,
  COMPLETION_FAILED,
  TARGET_FAILED,
  EXECUTION_FAILED,
  CORE_FAILED,
};

class VulkanLibplaceboProducerBundle;

struct VulkanLibplaceboProducerBundleResult
{
  VulkanLibplaceboProducerBundleStatus status{
      VulkanLibplaceboProducerBundleStatus::INVALID_DEVICE};
  std::unique_ptr<VulkanLibplaceboProducerBundle> bundle;
  std::string diagnostic;

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanLibplaceboProducerBundleStatus::SUCCESS && bundle != nullptr;
  }
};

//! Immutable output policy selected by the existing preparation owner BEFORE GPU issue.
struct VulkanJoinedProducerOutputBinding
{
  VulkanOutputTransformContract transform;
  uint64_t outputTransformGeneration{};
  uint64_t realizationGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return transform.IsValid() && transform.logicalComposition && outputTransformGeneration &&
           realizationGeneration && transform.range == KODI::VIDEO::OutputColorRange::FULL;
  }
};

//! Exact native borrow. WSI owns the cached wrapper and return wait. The producer
//! resolves the wrapper through its existing backend; no caller-supplied texture.
struct VulkanJoinedProducerDirectDestination
{
  const VulkanWaylandPresentationTarget& owner;
  VulkanWaylandFrameLifecycle& lifecycle;
  VulkanWaylandSwapchain& swapchain;
  VulkanWaylandDirectWriteTarget target;
};

//! Call-scoped borrow of the selected GUI and exactly one destination. Neither
//! form grants presentation selection authority. Direct WSI has no pool lease.
struct VulkanJoinedProducerDestination
{
  VulkanGuiTargetPool& guiPool;
  VulkanGuiCompletedTargetLease& gui;
  VulkanOutputTargetLease* output{};
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  VulkanGuiCurrentContentIdentity guiContent;
  VulkanOutputTargetHandle outputHandle;
  KODI::VIDEO::LIBPLACEBO::LibplaceboGuiRowOrder rowOrder;
  VulkanJoinedProducerOutputBinding binding;
  //! Explicit same-ticket recovery, only after the previous exact output is retired.
  std::optional<VulkanOutputTargetHandle> retiredOutput{};
  // Call-scoped proof from the owner of the physically active PTA target.
  // Never supplied by a preparing successor or reconstructed from a work ticket.
  std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> activeTarget{};
  // Set only by the exact geometry preparation owner. Absent means full canvas.
  std::optional<KODI::VIDEO::TargetPixelBounds> videoRectangle{};
  const VulkanJoinedProducerDirectDestination* direct{};
  //! Explicit same-ticket recovery of a picture whose previous output was a direct WSI write.
  //! The caller attests the exact paused hold of the CURRENT ticket; the producer requires its
  //! own transferred direct record for the same retained slot. Pool destination only.
  bool heldDirectRecovery{};
};

//! Producer completion only; does not grant selection/adoption or native presentation.
struct VulkanJoinedProducerCompletion
{
  KODI::VIDEO::VideoPresentationWorkTicket ticket;
  VulkanGuiCurrentContentIdentity guiContent;
  VulkanOutputTargetHandle outputHandle;
  KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
  VulkanCompletionToken completion;
  KODI::VIDEO::LinearSignalEnvelope signalEnvelope;
  KODI::VIDEO::OutputEncoding encoding{KODI::VIDEO::OutputEncoding::INVALID};
  VkFormat format{VK_FORMAT_UNDEFINED};
  float guiReferenceWhiteNits{};
  std::optional<bool> qualifiedRpuRenderInputAttached;
  VulkanJoinedProducerOutputBinding binding;
  std::optional<KODI::VIDEO::VideoPresentationDirectOutputIdentity> directOutput{};
  std::optional<VulkanGpuCompletionDependency> directDependency{};
  //! Revocation removes presentation authority, not the acquired-image release obligation.
  bool directReleaseOnly{};

  //! Product identity only, never a scheduler permit or a new completion authority.
  [[nodiscard]] bool Matches(const VulkanOutputTargetView& view,
                             const VulkanOutputTargetLease& lease,
                             const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& expectedTicket,
                             const std::optional<VulkanGuiCurrentContentIdentity>& expectedGui,
                             const VulkanCompletionToken& expectedCompletion,
                             uint64_t transformGeneration,
                             uint64_t realizationGeneration) const noexcept
  {
    return !directOutput && !directDependency && binding.IsValid() && view.IsValid() && ticket.IsValid() && work.IsValid() &&
           work.resource.primaryHandle == std::optional{ticket.handle} &&
           work.fieldRealization.field == KODI::VIDEO::LIBPLACEBO::RendererFieldSelection::FULL &&
           work.fieldRealization.pass == KODI::VIDEO::LIBPLACEBO::RendererFieldPass::FRAME &&
           !work.fieldRealization.outputOperation && guiContent.IsValid() &&
           guiContent.target.executionContext == view.handle.executionContext &&
           ticket.executionContextGeneration == view.handle.executionContext.contextGeneration &&
           expectedTicket == std::optional{ticket} && expectedGui == std::optional{guiContent} &&
           outputHandle == view.handle && lease.Handle() == view.handle &&
           lease.View().image == view.image && lease.View().imageView == view.imageView &&
           lease.View().format == view.format && lease.View().extent.width == view.extent.width &&
           lease.View().extent.height == view.extent.height && lease.View().layout == view.layout &&
           completion == expectedCompletion && lease.HasCompletedLibplaceboWrite(completion) &&
           format == view.format && encoding == binding.transform.encoding &&
           (binding.transform.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR
                ? binding.transform.MatchesSdrOutputFormat(view.format)
                : binding.transform.MatchesHdrOutputFormat(view.format)) &&
           binding.transform.inputExecutionContext == view.handle.executionContext &&
           binding.transform.outputWidth == view.extent.width &&
           binding.transform.outputHeight == view.extent.height &&
           guiReferenceWhiteNits == binding.transform.sdrReferenceWhiteNits &&
           transformGeneration == binding.outputTransformGeneration &&
           realizationGeneration == binding.realizationGeneration &&
           signalEnvelope.IsAssociatedWith(view.handle.targetGeneration);
  }
};

class VulkanLibplaceboProducerBundle final
{
public:
  VulkanLibplaceboProducerBundle(const VulkanLibplaceboProducerBundle&) = delete;
  VulkanLibplaceboProducerBundle& operator=(const VulkanLibplaceboProducerBundle&) = delete;

  [[nodiscard]] static VulkanLibplaceboProducerBundleResult Create(
      const VulkanLibplaceboProducerBundleRequest& request);

  [[nodiscard]] VulkanLibplaceboBackend& Backend() noexcept { return *m_backend; }
  //! Exact-wrapper host readiness gate used by the existing runtime retirement owner.
  //! This does not wait or release the backend; false leaves the producer graph owned.
  [[nodiscard]] bool CanShutdownBackend() const noexcept
  {
    return m_backend && m_backend->CanShutdown();
  }
  [[nodiscard]] CVulkanLibplaceboRenderTargetProvider& TargetRealizer() noexcept
  {
    return *m_targetRealizer;
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::VulkanLibplaceboCompletionProvider& CompletionProvider()
  {
    return *m_completionProvider;
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderCore& Core() noexcept { return *m_core; }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderExecutor& Executor() noexcept
  {
    return *m_executor;
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::CLibplaceboRendererSlots& Slots() noexcept
  {
    return *m_slots;
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool& TargetPool() noexcept
  {
    return *m_targetPool;
  }
  [[nodiscard]] VulkanCompletedVideoTargetPublication& Publication() noexcept
  {
    return m_publication;
  }
  [[nodiscard]] const VulkanCompletedVideoTargetPublication& Publication() const noexcept
  {
    return m_publication;
  }
  [[nodiscard]] bool HasActiveTransaction() const noexcept { return m_work.has_value(); }
  [[nodiscard]] bool HasJoinedTransaction() const noexcept { return m_joinedTarget != nullptr; }
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket> JoinedReadyTicket()
      const noexcept
  {
    return m_joinedReady ? std::optional{m_joinedReady->ticket} : std::nullopt;
  }
  //! Non-owning observation. The caller holds the graph operation claim. The original
  //! output pool must outlive the producer's retained renderer slot.
  [[nodiscard]] std::optional<VulkanOutputTargetHandle> ObserveRetiredJoinedOutput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const VulkanOutputTargetPool& pool) const noexcept;
  //! Nullopt means the physical slot owner could not be inspected; it is not absence.
  [[nodiscard]] std::optional<bool> ObserveRetainedRendererFrame(
      const RenderFrameHandle& handle) const noexcept;
  // Caller holds the graph operation claim. Observation grants no publication authority.
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency>
  ObservePendingRenderCompletion() const noexcept;
  [[nodiscard]] bool CanDeferPendingRenderReconciliation() const noexcept;
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>&
  PendingWorkTicket() const noexcept
  {
    return m_workTicket;
  }
  [[nodiscard]] bool HasPreparedCandidate(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
  {
    return m_publication.HasPrepared(ticket);
  }
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  PreparedCandidateTicket() const noexcept
  {
    return m_publication.PreparedCandidateTicket();
  }
  [[nodiscard]] bool RevokePreparedCandidate(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  [[nodiscard]] KODI::UTILS::FlightVideoWorkIdentity CurrentFlightIdentity() const noexcept;
  [[nodiscard]] const KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomain& ExecutionDomain() const
      noexcept
  {
    return m_executionDomain;
  }
  [[nodiscard]] constexpr KODI::VIDEO::VideoRenderTargetColorState::TargetMode ColorMode() const
      noexcept
  {
    return KODI::VIDEO::VideoRenderTargetColorState::TargetMode::LINEAR_COMPOSITION_OUTPUT;
  }

  // RenderManager reserves presentation slot zero. The remaining slots are
  // backed by the same bounded target/renderer-slot capacity used here.
  [[nodiscard]] uint32_t PresentationBufferCapacity() const noexcept
  {
    return m_request.targetPoolCapacity;
  }

  // CLibplaceboRenderExecutor validates interlaced TOP/BOTTOM FIELD0/FIELD1
  // realizations and CLibplaceboRenderParamsBuilder supplies Bob deinterlacing
  // parameters. This is separate from source-storage importer availability.
  [[nodiscard]] bool SupportsFieldAwareExecution() const noexcept
  {
    return m_executor != nullptr;
  }
  [[nodiscard]] bool SupportsHdr10SignalContainment() const noexcept
  {
    return m_executor != nullptr;
  }
  [[nodiscard]] KODI::VIDEO::DolbyVisionProcessingCapability DolbyVisionCapability() const noexcept
  {
    return m_executor ? KODI::VIDEO::LIBPLACEBO::LibplaceboDolbyVisionCapability()
                      : KODI::VIDEO::DolbyVisionProcessingCapability::NONE;
  }

  [[nodiscard]] bool PrepareTarget(
      const KODI::VIDEO::LIBPLACEBO::RendererSlotHandle& slot,
      const ::VideoPictureIdentity& source,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity& work,
      uint32_t width,
      uint32_t height);

  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult ExecuteProduction(
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::VideoColorRenderRequest& color,
      KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter& importer,
      uint32_t width,
      uint32_t height,
      uint64_t runtimeGeneration = 0,
      KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* secondaryImporter = nullptr,
      KODI::VIDEO::LIBPLACEBO::CLibplaceboResourcePreparationOwner* preparationOwner = nullptr,
      VulkanJoinedProducerDestination* joined = nullptr);

  //! The consuming runtime must still validate selection, GUI/subtitle/geometry and output
  //! authority, and observe the output pool's own completion before presentation.
  [[nodiscard]] std::optional<VulkanJoinedProducerCompletion> TakeJoinedCompletion(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const VulkanOutputTargetHandle& output) noexcept;
  //! Transfer terminal direct-write evidence once, never as an offscreen publication.
  [[nodiscard]] std::optional<VulkanJoinedProducerCompletion> TakeDirectJoinedCompletion(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      const KODI::VIDEO::VideoPresentationDirectOutputIdentity& output) noexcept;

  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource* Target() const noexcept;

  // RenderManager's logical retirement and physical release are separate
  // from producer transaction reconciliation. These adapters keep the exact
  // renderer-slot lifetime under the same backend/importer authorities that
  // created it.
  [[nodiscard]] RendererRetirementNotificationStatus RetireRendererFrame(
      const RenderFrameHandle& handle, RendererRetirementReason reason);
  [[nodiscard]] RendererReleaseStatus ReleaseRendererFrame(
      const RenderFrameHandle& handle,
      KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter& softwareImporter,
      KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter& vaapiImporter,
      KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* vulkanImporter = nullptr);

  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult Reconcile(
      const ::VideoPictureIdentity& presentationSource,
      const ::VideoSourceLifetimeIdentity& currentLifetime,
      const KODI::VIDEO::GuiCompositionColorDomain& color,
      bool referenceWhiteIsSdr = true,
      bool alphaOpaque = true);

  //! Reconcile one authentic queued ticket into the bounded preparation owner,
  //! without replacing the semantic CURRENT publication.
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ReconcileForPreparation(
      CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      const VideoPictureIdentity& schedulerCurrent,
      const KODI::VIDEO::GuiCompositionColorDomain& color) noexcept;

  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquirePreparationRead(
      CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus AdoptPrepared(
      CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;

  //! Poll exact submitted consumers of published T and reclaim only targets whose
  //! completion authority has confirmed release. Called from runtime-owner progression even
  //! when no new producer transaction is pending.
  void ProgressReadCompletions() noexcept { ReclaimTargets(); }

private:
  struct InvalidRequestDiagnosticKey
  {
    uint64_t epoch{};
    uint64_t sequence{};
    uint64_t timeline{};
    uint64_t rendererGeneration{};
    uint64_t runtimeGeneration{};
    uint64_t ticketAuthority{};
    uint64_t ticketValue{};
    uint64_t slotIndex{};
    uint64_t slotGeneration{};
    uint64_t targetGeneration{};
    uint64_t processingPath{};
    uint64_t reshapeMode{};
    uint64_t outputEncoding{};
    uint64_t outputMode{};
    uint16_t boundary{};
    std::string_view predicate;

    [[nodiscard]] bool operator==(const InvalidRequestDiagnosticKey& other) const noexcept
    {
      return epoch == other.epoch && sequence == other.sequence && timeline == other.timeline &&
             rendererGeneration == other.rendererGeneration &&
             runtimeGeneration == other.runtimeGeneration && ticketAuthority == other.ticketAuthority &&
             ticketValue == other.ticketValue && slotIndex == other.slotIndex &&
             slotGeneration == other.slotGeneration && targetGeneration == other.targetGeneration &&
             processingPath == other.processingPath && reshapeMode == other.reshapeMode &&
             outputEncoding == other.outputEncoding && outputMode == other.outputMode &&
             boundary == other.boundary && predicate == other.predicate;
    }
  };

  VulkanLibplaceboProducerBundle() = default;

  [[nodiscard]] bool ShouldRecordInvalidRequest(const InvalidRequestDiagnosticKey& key) noexcept;
  void RecordInvalidRequest(const VideoPicture& picture,
                            const KODI::VIDEO::QualifiedVideoExecution& execution,
                            const KODI::VIDEO::VideoColorRenderRequest& color,
                            uint64_t runtimeGeneration,
                            const char* predicate,
                            uint16_t boundary,
                            uint16_t innerResult,
                            const KODI::VIDEO::LIBPLACEBO::LibplaceboImportedResourceLayout* imported,
                            const KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource* target);

  void ReclaimTargets() noexcept;
  void ClearCompletedTransaction() noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult ReconcileInternal(
      const VideoPictureIdentity& presentationSource,
      const VideoSourceLifetimeIdentity& currentLifetime,
      const KODI::VIDEO::GuiCompositionColorDomain& color,
      bool referenceWhiteIsSdr,
      bool alphaOpaque,
      CRenderManager* preparationAuthority,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot* preparationSnapshot);
  [[nodiscard]] bool RollbackImportedResource(
      const KODI::VIDEO::LIBPLACEBO::RendererSlotHandle& slot,
      const KODI::VIDEO::LIBPLACEBO::PresentationResourceLease& resource,
      const KODI::VIDEO::LIBPLACEBO::LibplaceboBackendSnapshot& backend,
      KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter& importer) noexcept;

  std::unique_ptr<VulkanLibplaceboBackend> m_backend;
  std::unique_ptr<VulkanCompletionAuthority> m_ownedCompletion;
  std::unique_ptr<CVulkanLibplaceboRenderTargetProvider> m_targetRealizer;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::VulkanLibplaceboCompletionProvider>
      m_completionProvider;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboIsolatedTargetPool> m_targetPool;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboRendererSlots> m_slots;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CVulkanLibplaceboRenderExecution> m_execution;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderCore> m_core;
  uint64_t m_coreRuntimeGeneration{};
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::CLibplaceboRenderExecutor> m_executor;
  std::optional<KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity> m_work;
  std::optional<::VideoPictureIdentity> m_source;
  std::optional<KODI::VIDEO::VideoPresentationWorkTicket> m_workTicket{};
  // Exact render-work evidence; cleared with the producer transaction.
  std::optional<bool> m_qualifiedRpuRenderInputAttached{};
  // The retained transaction's render call failed. Its completion is contained, never published.
  bool m_renderFailed{false};
  std::optional<KODI::VIDEO::LIBPLACEBO::IsolatedTargetReservation> m_targetReservation;
  // One logical work record under the same m_work/slots/completion owner. No physical
  // allocation or ownership of the persistent wrapper is transferred to this record.
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::LibplaceboRenderTargetResource> m_joinedTarget;
  std::optional<VulkanJoinedProducerCompletion> m_joinedEvidence;
  std::optional<VulkanJoinedProducerCompletion> m_joinedReady;
  // Bounded by the existing renderer slot count. Identity evidence only: neither the
  // output pool nor the decoder import is retained by this record.
  struct RetainedJoinedOutput
  {
    KODI::VIDEO::VideoPresentationWorkTicket ticket;
    KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity work;
    VulkanOutputTargetHandle output;
    const VulkanOutputTargetPool* owner{};
    bool receiptTransferred{};
  };
  std::vector<std::optional<RetainedJoinedOutput>> m_retainedJoinedOutputs;
  std::optional<KODI::VIDEO::LIBPLACEBO::RendererWorkIdentity> m_revokedCompletedWork;
  KODI::VIDEO::LinearSignalEnvelopePolicyIdentity m_signalEnvelopePolicy;
  KODI::VIDEO::LinearSignalEnvelope m_signalEnvelope;
  std::mutex m_invalidRequestDiagnosticMutex;
  std::optional<InvalidRequestDiagnosticKey> m_lastInvalidRequestDiagnostic;
  KODI::VIDEO::LIBPLACEBO::LibplaceboExecutionDomain m_executionDomain;
  uint64_t m_runtimeGeneration{};
  uint64_t m_pendingReconcileDiagnosticPolls{};
  VulkanCompletedVideoTargetPublication m_publication;
  VulkanLibplaceboProducerBundleRequest m_request;
};
} // namespace KODI::RENDERING::VULKAN
