#pragma once

#include "VulkanLibplaceboProducerBundle.h"
#include "VulkanNativeOutputPolicy.h"
#include "VulkanRuntimeFoundation.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/LibplaceboFrameImporter.h"
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufFrameImporter.h"
#if defined(HAVE_LIBVA)
#include "cores/VideoPlayer/VideoRenderers/LibPlacebo/VaapiDmaBufExportAdapter.h"
#endif
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "rendering/GraphicsExecutionContext.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace KODI::RENDERING::VULKAN
{
namespace TEST
{
class VulkanRuntimeVideoGraphTestAccess;
}

enum class VulkanRuntimeVideoGraphStatus
{
  SUCCESS,
  INVALID_INPUT,
  PRODUCER_FAILED,
};

// Topology admission is distinct from producer lifetime and GPU execution.
// A graph can be published to renderer creation while waiting for the existing
// coordinator transaction to reach its normal rearm boundary.
enum class VulkanVideoGraphAttachmentState
{
  ACTIVE,
  PENDING,
  CANCELLED,
  RETIRED,
};

struct VulkanRuntimeVideoGraphInput
{
  VulkanRuntimeFoundation& foundation;
  VulkanLibplaceboProducerBundleRequest request;
  uint64_t runtimeGeneration{};
  std::optional<VulkanNativeOutputPolicySnapshot> outputPolicy;

  VulkanRuntimeVideoGraphInput(
      VulkanRuntimeFoundation& foundation,
      VulkanLibplaceboProducerBundleRequest request,
      uint64_t runtimeGeneration = 0,
      std::optional<VulkanNativeOutputPolicySnapshot> outputPolicy = std::nullopt)
    : foundation(foundation),
      request(std::move(request)),
      runtimeGeneration(runtimeGeneration),
      outputPolicy(std::move(outputPolicy))
  {
  }
};

class VulkanRuntimeVideoGraph final
{
public:
  VulkanRuntimeVideoGraph(const VulkanRuntimeVideoGraph&) = delete;
  VulkanRuntimeVideoGraph& operator=(const VulkanRuntimeVideoGraph&) = delete;
  ~VulkanRuntimeVideoGraph()
  {
    m_attachmentState.store(VulkanVideoGraphAttachmentState::RETIRED,
                            std::memory_order_release);
  }

  [[nodiscard]] static std::pair<VulkanRuntimeVideoGraphStatus,
                                 std::unique_ptr<VulkanRuntimeVideoGraph>>
  Create(const VulkanRuntimeVideoGraphInput& input);

  [[nodiscard]] VulkanLibplaceboProducerBundle& Producer() noexcept { return *m_producer; }
  [[nodiscard]] const VulkanLibplaceboProducerBundle& Producer() const noexcept
  {
    return *m_producer;
  }
  [[nodiscard]] std::shared_ptr<std::atomic_bool> RuntimeValidityToken() const noexcept
  {
    return m_runtimeValid;
  }
  void SetAcceptingNewWork(bool accepting) noexcept
  {
    m_acceptingNewWork.store(accepting, std::memory_order_release);
  }
  [[nodiscard]] VulkanVideoGraphAttachmentState AttachmentState() const noexcept
  {
    return m_attachmentState.load(std::memory_order_acquire);
  }
  [[nodiscard]] bool IsAcceptingNewWork() const noexcept
  {
    return m_acceptingNewWork.load(std::memory_order_acquire);
  }
  void SetPublicationSourceAuthority(
      std::optional<::VideoPictureIdentity> source) noexcept
  {
    if (source && !source->IsPresentationAdmissible())
      source.reset();
    m_publicationSourceAuthority = std::move(source);
  }
  void SetCanonicalSourceLifetimeAuthority(
      ::VideoSourceLifetimeIdentity lifetime) noexcept
  {
    std::lock_guard lock(m_sourceLifetimeMutex);
    const auto previous = m_canonicalSourceLifetimeAuthority;
    if (lifetime.IsValid())
      m_canonicalSourceLifetimeAuthority = lifetime;
    else
      m_canonicalSourceLifetimeAuthority.reset();
    if (previous != m_canonicalSourceLifetimeAuthority)
    {
      ++m_canonicalSourceLifetimeAuthorityGeneration;
      if (m_canonicalSourceLifetimeAuthorityGeneration == 0)
        ++m_canonicalSourceLifetimeAuthorityGeneration;
    }
  }
  [[nodiscard]] bool SetAttachmentPending() noexcept
  {
    if (m_producer && !m_producer->HasActiveTransaction() && !m_pendingSubmission &&
        !m_pendingBobOperation)
    {
      auto expected = VulkanVideoGraphAttachmentState::ACTIVE;
      return m_attachmentState.compare_exchange_strong(
          expected, VulkanVideoGraphAttachmentState::PENDING, std::memory_order_acq_rel);
    }
    return false;
  }
  [[nodiscard]] bool ActivateAttachment() noexcept
  {
    auto expected = VulkanVideoGraphAttachmentState::PENDING;
    return m_attachmentState.compare_exchange_strong(
        expected, VulkanVideoGraphAttachmentState::ACTIVE, std::memory_order_acq_rel);
  }
  [[nodiscard]] bool CancelPendingAttachment() noexcept
  {
    auto expected = VulkanVideoGraphAttachmentState::PENDING;
    return m_attachmentState.compare_exchange_strong(
        expected, VulkanVideoGraphAttachmentState::CANCELLED, std::memory_order_acq_rel);
  }
  void Invalidate() noexcept
  {
    if (m_runtimeValid)
      m_runtimeValid->store(false, std::memory_order_release);
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter* ImporterFor(
      const VideoPicture& picture) noexcept;
  [[nodiscard]] bool SupportsSoftwareImport() const noexcept
  {
    return m_softwareImporter != nullptr;
  }
  [[nodiscard]] bool SupportsHardwareImport() const noexcept
  {
    return m_vaapiImporter != nullptr || m_vulkanImporter != nullptr;
  }
  [[nodiscard]] bool SupportsFieldAwareExecution() const noexcept
  {
    return m_producer && m_producer->SupportsFieldAwareExecution();
  }
  [[nodiscard]] bool SupportsHdr10SignalContainment() const noexcept
  {
    return m_producer && m_producer->SupportsHdr10SignalContainment();
  }
  [[nodiscard]] KODI::VIDEO::DolbyVisionProcessingCapability DolbyVisionCapability() const noexcept
  {
    return m_producer ? m_producer->DolbyVisionCapability()
                      : KODI::VIDEO::DolbyVisionProcessingCapability::NONE;
  }
  [[nodiscard]] uint32_t PresentationBufferCapacity() const noexcept
  {
    return m_producer ? m_producer->PresentationBufferCapacity() : 0;
  }
  [[nodiscard]] static KODI::VIDEO::SourceImportCapability ResolveSourceImportCapability(
      bool software, bool hardware, bool fieldAwareExecution) noexcept
  {
    if (fieldAwareExecution && (software || hardware))
      return KODI::VIDEO::SourceImportCapability::FIELD_AWARE_IMPORTABLE;
    if (software || hardware)
      return KODI::VIDEO::SourceImportCapability::PROGRESSIVE_IMPORTABLE;
    return KODI::VIDEO::SourceImportCapability::UNSUPPORTED;
  }
  [[nodiscard]] static constexpr bool IsImportRouteRuntimeEligible(
      std::optional<KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind> route,
      bool nativeVulkanRuntimeActive) noexcept
  {
    return route.has_value() &&
           (*route != KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind::VULKAN_FRAME ||
            nativeVulkanRuntimeActive);
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult Submit(
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::VideoColorRenderRequest& color,
      uint32_t width,
      uint32_t height,
      std::optional<KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity>
          successorField = std::nullopt) noexcept;
  [[nodiscard]] const GraphicsExecutionContextIdentity& ExecutionContext() const noexcept
  {
    return m_identity;
  }
  [[nodiscard]] uint64_t RuntimeGeneration() const noexcept { return m_runtimeGeneration; }
  [[nodiscard]] const std::optional<VulkanNativeOutputPolicySnapshot>& OutputPolicy() const noexcept
  {
    return m_outputPolicy;
  }
  [[nodiscard]] bool HasOutstandingOwnership() const noexcept
  {
    return m_producer &&
           (m_producer->HasActiveTransaction() ||
            m_producer->Publication().HasOutstandingReadOwnership() ||
            static_cast<bool>(m_pendingBobOperation));
  }
  [[nodiscard]] bool HasPendingSubmission() const noexcept
  {
    return m_pendingSubmission.has_value();
  }
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ReconcilePendingSubmission() noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ReconcilePendingSubmissionForPreparation(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus AcquirePreparationRead(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot,
      VulkanCompletedVideoTargetPreparationReadLease& lease) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetReadStatus RetainPreparedRead(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] bool HasPreparedRead() const noexcept
  {
    return m_preparationRead && m_preparationRead->IsValid();
  }
  //! Read-only projection of the producer publication's exact retained preparation candidate.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  PreparedCandidateTicket() const noexcept
  {
    return m_producer ? m_producer->PreparedCandidateTicket() : std::nullopt;
  }
  //! Read-only projection of the one bounded queued-preparation source: prefer a retained
  //! completed candidate, otherwise expose the exact in-flight producer ticket for completion
  //! reconciliation. This does not create or retain candidate state.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  PreparationCandidateTicket() const noexcept
  {
    if (!m_producer)
      return std::nullopt;
    if (const auto prepared = m_producer->PreparedCandidateTicket())
      return prepared;
    if (m_producer->HasActiveTransaction())
      return m_producer->PendingWorkTicket();
    return std::nullopt;
  }
  [[nodiscard]] const VulkanCompletedVideoTargetPreparationReadLease* PreparedRead() const noexcept
  {
    return HasPreparedRead() ? &*m_preparationRead : nullptr;
  }
  [[nodiscard]] std::optional<VulkanCompletedVideoTargetPreparationReadLease>
  TakePreparedRead(const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  void ProgressPreparedRead(::CRenderManager& renderManager) noexcept;
  [[nodiscard]] VulkanCompletedVideoTargetPublicationStatus AdoptPrepared(
      ::CRenderManager& renderManager,
      const KODI::VIDEO::VideoPresentationPreparationSnapshot& snapshot) noexcept;
  [[nodiscard]] RendererRetirementNotificationStatus RetireFrame(
      const RenderFrameHandle& handle, RendererRetirementReason reason);
  [[nodiscard]] RendererReleaseStatus TryReleaseBuffer(const RenderFrameHandle& handle);

private:
  friend class TEST::VulkanRuntimeVideoGraphTestAccess;

  struct PendingBobOperation;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::RendererCompletionReconcileResult
  ProgressPendingBobOperation() noexcept;
  [[nodiscard]] KODI::VIDEO::LIBPLACEBO::LibplaceboRenderResult SubmitOperation(
      const VideoPicture& picture,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::LIBPLACEBO::RendererFieldRealizationIdentity field,
      const KODI::VIDEO::VideoColorRenderRequest& color,
      uint32_t width,
      uint32_t height) noexcept;

  [[nodiscard]] bool RevokePreparedCandidate(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;

  VulkanRuntimeVideoGraph(VulkanRuntimeFoundation& foundation,
                          std::unique_ptr<VulkanLibplaceboProducerBundle> producer,
                          std::unique_ptr<KODI::RENDERING::IGraphicsExecutionContextObserver>
                              contextObserver,
                          std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter>
                              softwareImporter,
                          std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter>
                              vaapiImporter,
                          std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter>
                              vulkanImporter,
#if defined(HAVE_LIBVA)
                          std::unique_ptr<KODI::VIDEO::LIBPLACEBO::IVaapiDmaBufExportAdapter>
                              vaapiExporter,
#endif
                          GraphicsExecutionContextIdentity identity,
                          uint64_t runtimeGeneration,
                          std::optional<VulkanNativeOutputPolicySnapshot> outputPolicy) noexcept
    : m_foundation(&foundation),
      m_producer(std::move(producer)),
      m_contextObserver(std::move(contextObserver)),
      m_softwareImporter(std::move(softwareImporter)),
      m_vaapiImporter(std::move(vaapiImporter)),
      m_vulkanImporter(std::move(vulkanImporter)),
#if defined(HAVE_LIBVA)
      m_vaapiExporter(std::move(vaapiExporter)),
#endif
      m_identity(identity),
      m_runtimeGeneration(runtimeGeneration),
      m_outputPolicy(std::move(outputPolicy))
  {
  }

  VulkanRuntimeFoundation* m_foundation{};
  std::unique_ptr<VulkanLibplaceboProducerBundle> m_producer;
  std::unique_ptr<KODI::RENDERING::IGraphicsExecutionContextObserver> m_contextObserver;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> m_softwareImporter;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> m_vaapiImporter;
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::ILibplaceboFrameImporter> m_vulkanImporter;
#if defined(HAVE_LIBVA)
  std::unique_ptr<KODI::VIDEO::LIBPLACEBO::IVaapiDmaBufExportAdapter> m_vaapiExporter;
#endif
  GraphicsExecutionContextIdentity m_identity;
  const uint64_t m_runtimeGeneration{};
  const std::optional<VulkanNativeOutputPolicySnapshot> m_outputPolicy;
  std::shared_ptr<std::atomic_bool> m_runtimeValid{std::make_shared<std::atomic_bool>(true)};
  std::atomic_bool m_acceptingNewWork{true};
  // Per-runtime, one-record-per-rejection-class diagnostics for Bob graph admission. This is
  // consulted only on a rejected submission, so normal frame admission has no extra work.
  std::atomic<uint32_t> m_bobAdmissionDiagnosticMask{0};
  std::atomic<VulkanVideoGraphAttachmentState> m_attachmentState{
      VulkanVideoGraphAttachmentState::ACTIVE};

  struct PendingSubmission
  {
    ::VideoPictureIdentity identity;
    RenderFrameHandle handle;
    KODI::VIDEO::GuiCompositionColorDomain color;
    std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> fieldOperation;
  };
  std::optional<PendingSubmission> m_pendingSubmission;
  std::shared_ptr<PendingBobOperation> m_pendingBobOperation;
  std::optional<::VideoPictureIdentity> m_publicationSourceAuthority;
  std::mutex m_sourceLifetimeMutex;
  std::optional<::VideoSourceLifetimeIdentity> m_canonicalSourceLifetimeAuthority;
  std::optional<VulkanCompletedVideoTargetPreparationReadLease> m_preparationRead;
  uint64_t m_canonicalSourceLifetimeAuthorityGeneration{0};
};
} // namespace KODI::RENDERING::VULKAN
