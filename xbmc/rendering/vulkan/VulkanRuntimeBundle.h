#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <limits>
#include <optional>
#include <utility>
#include <vector>
#include "VulkanRuntimeFoundation.h"
#include "rendering/vulkan/wayland/VulkanRuntimeWaylandTarget.h"
#include "rendering/vulkan/wayland/VulkanGamescopePqActivation.h"
#include "VulkanRuntimeGuiGraph.h"
#include "VulkanRuntimeVideoGraph.h"
#include "VulkanRuntimeCompositionGraph.h"
#include "VulkanRuntimeSdrOutputGraph.h"
#include "VulkanRuntimePqOutputGraph.h"
#include "VulkanRuntimePqOutputContract.h"
#include "VulkanRuntimePqPresentationGraph.h"
#include "VulkanRuntimePresentationGraph.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFactory.h"
#include "VulkanRuntimeFrameCoordinator.h"
#include "VulkanDescriptorNativeApi.h"
#include "utils/FlightRecorder.h"
#include "VulkanNativeOutputPolicy.h"
#include <string>
#include <string_view>
#include "cores/VideoPlayer/VideoOutputSemanticTypes.h"
#include "cores/VideoPlayer/VideoColorPolicy.h"
#include "cores/VideoPlayer/PresentationTargetCoordinator.h"
#include "windowing/RuntimeOutputRequest.h"

class CRenderManager;

namespace KODI::RENDERING::VULKAN::TEST
{
class VulkanRuntimeBundleTestAccess;
class VulkanRuntimeGenerationControllerTestAccess;
}

namespace KODI::WINDOWING::WAYLAND
{
class CWaylandCandidateImageDescriptionOwner;
class CWinSystemWaylandVulkan;
}

namespace KODI::RENDERING::VULKAN
{
enum class VulkanNativeProgressOrigin : uint8_t
{
  UNSPECIFIED,
  RENDERER_BEGIN,
  WAYLAND_PRESENT_LATE_T,
  WAYLAND_PRESENT_OUTPUT_DISPOSITION,
  VIDEO_GRAPH_DETACH,
  CANDIDATE_EXECUTION,
  QUIESCE_DRAIN,
  WAYLAND_PRESENT_GUI_ONLY_PQ,
  WAYLAND_PRESENT_LATE_NORMAL_VIDEO_GUI,
};

class VulkanRuntimeExecutionAuthority;
class VulkanRuntimeGenerationController;
}

namespace KODI::RENDERING::VULKAN
{

// Runtime lifecycle/execution admission only. Physical presentation roles are owned by the
// backend-neutral PresentationTargetAuthority and must not be inferred from this enum.
enum class VulkanRuntimeState
{
  UNINITIALIZED,
  PREPARING,
  READY,
  ACTIVE,
  QUIESCING,
  QUIESCENT,
  RETIRING,
  TERMINAL,
};

//! Owner scheduling result, never presentation authority.
enum class VulkanOwnerFrameProgress
{
  REJECTED,
  RECONCILIATION_ATTEMPTED,
  // Value 2 was the retired downstream-pending flight diagnostic.
};

struct VulkanRuntimeRealizationKey
{
  KODI::WINDOWING::PresentationSurfaceIdentity surface;
  KODI::WINDOWING::PresentationGeneration presentation;
  KODI::WINDOWING::PresentationDrawableGeneration drawable;
  GraphicsPhysicalDeviceIdentity physicalDevice{GraphicsPhysicalDeviceIdentity::UNKNOWN};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return surface.IsValid() && presentation.IsValid() && drawable.IsValid();
  }
  friend bool operator==(const VulkanRuntimeRealizationKey&,
                         const VulkanRuntimeRealizationKey&) = default;
};

struct VulkanRuntimeOutstandingOwnership
{
  bool gui{};
  bool composition{};
  bool output{};
  bool presentation{};
  bool video{};

  [[nodiscard]] bool Empty() const noexcept
  {
    return !gui && !composition && !output && !presentation && !video;
  }
  friend bool operator==(const VulkanRuntimeOutstandingOwnership&,
                         const VulkanRuntimeOutstandingOwnership&) = default;
};

//! Snapshot certificate for retiring one runtime while the shared Foundation remains live.
//! Foreign runtime commands are tolerated only when their immutable origins and local resource
//! dependency contracts are exact; this runtime's work and all unknown work must be absent.
struct VulkanRuntimeLocalQuiescenceCertificate
{
  bool nativeTrackingRequired{};
  VulkanCommandOrigin runtime;
  VulkanRuntimeOutstandingOwnership graphOwnership;
  // A still-enqueued native present belongs to the retained predecessor.
  // Never use this exception to authorize resource destruction or shutdown.
  bool deferredNativePresentRelease{};
  std::optional<VulkanGuiRetainedContentLeaseIdentity> retainedGuiContent;
  VulkanGuiRetainedContentQualification retainedGuiQualification;
  VulkanCommandShutdownObservation foundationCommands;

  [[nodiscard]] bool IsComplete() const noexcept
  {
    const bool retainedGuiOnly = graphOwnership.gui && retainedGuiContent &&
                                 retainedGuiContent->IsValid() &&
                                 !graphOwnership.composition && !graphOwnership.output &&
                                 !graphOwnership.presentation && !graphOwnership.video;
    if (!graphOwnership.Empty() && !retainedGuiOnly)
      return false;
    if (!nativeTrackingRequired)
      return foundationCommands.obligations.empty();
    if (!runtime.IsValid() || !foundationCommands.commandPoolAvailable ||
        foundationCommands.status == VulkanCommandShutdownObservationStatus::TERMINAL_FAILURE ||
        runtime.executionContext.backendType != GraphicsBackendType::VULKAN)
      return false;
    for (const auto& command : foundationCommands.obligations)
    {
      const auto& origin = command.origin;
      if (!origin.IsValid() || !origin.runtimeLocalDependenciesQualified ||
          origin.executionContext != runtime.executionContext ||
          origin.ownerIdentity == runtime.ownerIdentity)
        return false;
    }
    return true;
  }

  [[nodiscard]] bool IsCompleteForSuccessorHandoff() const noexcept
  {
    if (!deferredNativePresentRelease || !graphOwnership.presentation)
      return false;
    // Recheck every other graph/command prerequisite. The strict IsComplete()
    // remains unchanged and must still be used for physical retirement.
    auto withoutDeferredWsi = *this;
    withoutDeferredWsi.deferredNativePresentRelease = false;
    withoutDeferredWsi.graphOwnership.presentation = false;
    return withoutDeferredWsi.IsComplete();
  }
};

enum class VulkanRuntimeOutputRealizationStatus
{
  SUCCESS,
  INVALID_STATE,
  UNSUPPORTED_OUTPUT_INTENT,
  INVALID_CONTRACT,
  INVALID_PRESENTATION_GENERATION,
  TARGET_PREPARATION_UNAVAILABLE,
  WAYLAND_TARGET_FAILED,
  OUTPUT_GRAPH_FAILED,
  PQ_GRAPH_FAILED,
  PRESENTATION_GRAPH_FAILED,
  PQ_PRESENTATION_GRAPH_FAILED,
  PRESENTATION_CONTRACT_UNAVAILABLE,
};

//! Candidate presentation readiness is distinct from candidate-local preparation.
//! BLOCKED candidates are complete and presentation-free, but must not enter the
//! activation transaction until the presentation authority changes.
enum class VulkanRuntimePresentationEligibility
{
  NOT_PREPARED,
  BLOCKED,
  ELIGIBLE,
};

enum class VulkanRuntimeCandidateImageDescriptionRetirementStatus
{
  NOT_REQUIRED,
  PENDING,
  COMPLETE,
  OWNER_UNAVAILABLE,
  OWNER_ADMISSION_CLOSED,
  IDENTITY_MISMATCH,
  RETIREMENT_FAILED,
};

struct VulkanRuntimeOutputRealizationResult
{
  VulkanRuntimeOutputRealizationStatus status{
      VulkanRuntimeOutputRealizationStatus::INVALID_STATE};
  VulkanRuntimeWaylandTargetStatus waylandTargetStatus{
      VulkanRuntimeWaylandTargetStatus::INVALID_INPUT};
  VulkanRuntimeSdrOutputGraphStatus outputGraphStatus{
      VulkanRuntimeSdrOutputGraphStatus::INVALID_INPUT};
  VulkanRuntimePresentationGraphStatus presentationGraphStatus{
      VulkanRuntimePresentationGraphStatus::INVALID_INPUT};
  VulkanRuntimePqOutputGraphStatus pqGraphStatus{VulkanRuntimePqOutputGraphStatus::INVALID_INPUT};
  VulkanRuntimePqPresentationGraphStatus pqPresentationGraphStatus{
      VulkanRuntimePqPresentationGraphStatus::INVALID_INPUT};
  bool irreversiblePresentationAttemptStarted{};

  [[nodiscard]] bool Succeeded() const noexcept
  {
    return status == VulkanRuntimeOutputRealizationStatus::SUCCESS;
  }
};

[[nodiscard]] const char* VulkanRuntimeOutputRealizationStatusToString(
    VulkanRuntimeOutputRealizationStatus status) noexcept;

struct VulkanRuntimeCapabilities
{
  std::string vendor;
  std::string renderer;
  std::string version;
  unsigned int versionMajor{};
  unsigned int versionMinor{};
  unsigned int maxTextureSize{2048};
};

//! Backend-neutral owner boundary for the single Vulkan execution bundle.
//! Native device, queue, completion, GUI, video, C1, O1B2 and WSI owners are
//! added by the admission/runtime slices without changing the render-system API.
class VulkanRuntimeBundle final
{
public:
  enum class VulkanNativePresentationDisposition
  {
    NONE,
    SUBMITTED,
    FAILED,
    DEFER_SURFACE_COMMIT,
    WAITING_FOR_FRAME_CALLBACK,
  };

  struct VulkanNativeFrameProgressResult
  {
    VulkanNativePresentationDisposition presentation{
        VulkanNativePresentationDisposition::NONE};
    bool submittedSourceLessPqOutput{};
    uint64_t submittedPqPublicationGeneration{};
    VulkanOutputTargetHandle submittedPqOutputHandle{};
    // Exact receipt of this invocation's lifecycle Present call, if reached.
    // A missing receipt is not an asynchronous completion or presentation permit.
    std::optional<VulkanWaylandPresentOperation> nativePresentOperation;
    // Exact source-bearing output ticket, only on accepted native submission.
    std::optional<KODI::VIDEO::VideoPresentationWorkTicket> submittedVideoWorkTicket;
  };

  enum class NativeCreateStatus
  {
    SUCCESS,
    INVALID_GRAPH,
    IDENTITY_MISMATCH,
    OWNER_IDENTITY_EXHAUSTED,
  };
  struct NativeGraphSet
  {
    // The execution domain is stable across runtime generations. Runtime bundles
    // share this owner; every graph below remains generation-local and unique.
    std::shared_ptr<VulkanRuntimeFoundation> foundation;
    std::unique_ptr<VulkanRuntimeWaylandTarget> wayland;
    std::unique_ptr<VulkanRuntimeGuiGraph> gui;
    std::unique_ptr<VulkanRuntimeVideoGraph> video;
    std::unique_ptr<VulkanRuntimeCompositionGraph> composition;
    std::unique_ptr<VulkanRuntimeSdrOutputGraph> output;
    std::unique_ptr<VulkanRuntimePqOutputGraph> pqOutput;
    std::unique_ptr<VulkanRuntimePresentationGraph> presentation;
    std::unique_ptr<VulkanRuntimePqPresentationGraph> pqPresentation;
  };
  using BeginCallback = bool (*)(void*) noexcept;
  using EndCallback = bool (*)(void*) noexcept;
  using PresentCallback = void (*)(void*, bool, bool) noexcept;
  using ResetCallback = bool (*)(void*, int, int) noexcept;

  struct OutputRealizationInput
  {
    KODI::VIDEO::OutputRealizationIntent intent;
    // Present for the existing video/system output-contract route. GUI-only PQ
    // derives its transform from immutable candidate-owned authorities instead.
    std::optional<VulkanOutputTransformContract> contract;
    // Present only for a GUI-only application output candidate. Unlike the video
    // adapter provenance, this request is the exact candidate policy authorization.
    std::optional<KODI::WINDOWING::RuntimeOutputRequest> runtimeOutputRequest;
    uint64_t presentationGeneration{};
    KODI::VIDEO::PresentationTargetIdentity presentationTargetIdentity;
    VulkanGraphicsPipelineNativeApi outputPipelineApi{};
    VulkanOwnedImageNativeApi outputImageApi{};
    VulkanOffscreenNativeApi outputOffscreenApi{};
    VulkanSdrOutputNativeApi outputApi{};
    VulkanFusedOutputNativeApi fusedOutputApi{};
    VulkanPqOutputNativeApi pqOutputApi{};
    // Zero selects the runtime's mode-specific default. A nonzero value is an explicit,
    // bounded PQ-target capacity request (the graph independently validates its range).
    std::size_t pqOutputTargetCount{};
    // Physical storage of a logical PQ output. LINEAR requires the candidate's own ext_linear
    // BT.2020 image description (linearHdrBt2020) and is never used for Gamescope WSI PQ.
    VulkanHdrPixelTransfer hdrPixelTransfer{VulkanHdrPixelTransfer::PQ};
    // Bounded output targets cover a published output, one queued prepared VIDEO_GUI output,
    // and one output transferred to presentation while the next frame is rendered. This is
    // allocation capacity only and grants no presentation or retirement authority.
    std::size_t sdrOutputTargetCount{3};
    VulkanDescriptorNativeApi descriptorApi{};
    VulkanWaylandPresentationNativeApi presentationApi{};
    VkSwapchainKHR oldSwapchain{VK_NULL_HANDLE};
    uint64_t swapchainGeneration{};
    std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>
        candidateImageDescription;
    // Gamescope-only PQ preparation. The native window owner must have
    // freshly probed this *successor* runtime against the selected output;
    // the associated metadata remains policy data until Stage 2D-C2 commit.
    std::optional<VulkanGamescopePqAuthorityCandidate> gamescopePqAuthority;
    std::optional<KODI::VIDEO::VideoStaticHdrMetadata> gamescopePqStaticMetadata;
    // Explicit, provenance-bound policy decision; an empty metadata payload alone is not OMIT.
    std::optional<VulkanGamescopePqSignalCertificate> gamescopePqSignalCertificate;
  };

  struct Callbacks
  {
    BeginCallback begin{};
    EndCallback end{};
    PresentCallback present{};
    ResetCallback reset{};
    void* context{};
  };

  VulkanRuntimeBundle() = default;
  explicit VulkanRuntimeBundle(VulkanRuntimeCapabilities capabilities) noexcept;
  VulkanRuntimeBundle(const VulkanRuntimeBundle&) = delete;
  VulkanRuntimeBundle& operator=(const VulkanRuntimeBundle&) = delete;
  VulkanRuntimeBundle(VulkanRuntimeBundle&&) noexcept = default;
  VulkanRuntimeBundle& operator=(VulkanRuntimeBundle&&) noexcept = default;
  ~VulkanRuntimeBundle();

  [[nodiscard]] static std::pair<NativeCreateStatus, std::unique_ptr<VulkanRuntimeBundle>>
  CreateNative(NativeGraphSet graphSet);

  [[nodiscard]] VulkanRuntimeFoundation* Foundation() noexcept
  {
    return m_native.foundation.get();
  }
  [[nodiscard]] const VulkanRuntimeFoundation* Foundation() const noexcept
  {
    return m_native.foundation.get();
  }
  [[nodiscard]] const std::shared_ptr<VulkanRuntimeFoundation>& FoundationDomain() const noexcept
  {
    return m_native.foundation;
  }

  [[nodiscard]] VulkanRuntimeState State() const noexcept { return m_state; }
  [[nodiscard]] bool IsReady() const noexcept
  {
    return m_state == VulkanRuntimeState::READY || m_state == VulkanRuntimeState::ACTIVE;
  }
  [[nodiscard]] bool IsActive() const noexcept { return m_state == VulkanRuntimeState::ACTIVE; }
  [[nodiscard]] bool IsPreparedForActivation() const noexcept
  {
    if (IsReady())
      return true;
    if (!m_nativeReady || m_state != VulkanRuntimeState::PREPARING || !m_outputPrepared ||
        !m_native.wayland || !m_native.wayland->IsCoreReady())
      return false;

    // Linear SDR is eligible only while it owns its exact prepared, still-unattached linear
    // description: the platform's surface-description activation attaches it after commit.
    if (m_native.output && !m_native.pqOutput && !m_native.pqPresentation)
      return m_outputTransform.sdrPixelTransfer != VulkanSdrPixelTransfer::LINEAR ||
             HasExactUnattachedLinearSdrDescription();

    const auto& pqRepresentation = m_native.wayland->PreparedPqPresentationRepresentation();
    return m_native.pqOutput && m_native.pqPresentation && m_pqOutputContract &&
           m_pqOutputContract->IsValid() && pqRepresentation && pqRepresentation->IsValid();
  }
  [[nodiscard]] bool IsInternallyPrepared() const noexcept
  {
    return IsPreparedForActivation() ||
           (m_nativeReady && m_state == VulkanRuntimeState::PREPARING && m_outputPrepared &&
            m_native.wayland && m_native.wayland->IsCoreReady() &&
            ((m_native.pqOutput && m_pqOutputContract) ||
             (m_native.output && m_candidateImageDescription &&
              m_outputTransform.sdrPixelTransfer == VulkanSdrPixelTransfer::LINEAR)));
  }
  //! The runtime's own linear SDR candidate description matches its FP16 transform, identity and
  //! reference white, is PENDING/READY, never retired and not yet attached.
  [[nodiscard]] bool HasExactUnattachedLinearSdrDescription() const noexcept;
  [[nodiscard]] bool IsPreparedWithoutPresentation() const noexcept
  {
    // OutputRealizationInput may carry a prospective logical target identity. That identity is
    // not current-presentation authority: the irreversible boundary is presentation commit and
    // binding the native presentation graph/target below.
    return IsInternallyPrepared() && m_state == VulkanRuntimeState::PREPARING &&
           m_native.wayland && m_native.wayland->IsCoreReady() &&
           !m_native.wayland->Target().IsReady() && !m_native.presentation &&
           !m_presentationCommitEntered && m_realizationGeneration == 0;
  }
  [[nodiscard]] VulkanRuntimePresentationEligibility PresentationEligibility() const noexcept
  {
    if (IsPreparedForActivation())
      return VulkanRuntimePresentationEligibility::ELIGIBLE;
    if (IsInternallyPrepared())
      return VulkanRuntimePresentationEligibility::BLOCKED;
    return VulkanRuntimePresentationEligibility::NOT_PREPARED;
  }
  //! After candidate T is sealed, permit only that exact admitted first picture to
  //! enter new candidate compositions. Pending GPU work may still reconcile; normal ACTIVE
  //! execution is unaffected. This does not retain or fabricate a presentation resource.
  [[nodiscard]] bool SealFirstCandidateCompositionSource(
      const VideoPictureIdentity& source) noexcept;
  [[nodiscard]] bool CanSealFirstCandidateCompositionSource(
      const VideoPictureIdentity& source) const noexcept;
  [[nodiscard]] bool PrepareActivation() noexcept;
  void CommitPreparedActivation() noexcept;
  void CancelPreparedActivation() noexcept;
  [[nodiscard]] bool CanAcceptNewWork() const noexcept
  {
    return m_state == VulkanRuntimeState::ACTIVE;
  }
  [[nodiscard]] bool BeginQuiesce() noexcept;
  // Only the final-shutdown controller can authorize discarding GUI content that has no
  // remaining composition, output, presentation, video or command-pool consumer.
  void AuthorizeFinalShutdownGuiRetirement() noexcept
  {
    m_finalShutdownGuiRetirementAuthorized = true;
  }
  //! Controller-authorized disposal for a staged candidate that never acquired first-present
  //! authority. This permits draining/discarding its unconsumed GUI materialization only.
  [[nodiscard]] bool AuthorizeUnpresentedCandidateRetirement() noexcept;
  //! Permanently suppress native output submission for this exact still-unpresented target.
  //! Used only after its initial PREPARING target has been authoritatively superseded.
  [[nodiscard]] bool RevokeUnsubmittedPresentationForSupersededTarget(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity) noexcept;
  [[nodiscard]] bool CanRevokeUnsubmittedPresentationForSupersededTarget(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity) noexcept;
  //! Reconcile only accepted work on the exact discarded GUI-only SDR successor.
  //! The caller owns the consumed compositor-discard authority. This does not revoke it.
  [[nodiscard]] bool ProgressDiscardedGuiGeometryPresentationRetirement(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity) noexcept;
  [[nodiscard]] bool ProgressTerminalSdrVideoPresentationRetirement(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity,
      const VulkanOutputTargetHandle& output) noexcept;
  [[nodiscard]] bool RevokeTerminalSdrVideoPresentation(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity,
      const VulkanOutputTargetHandle& output,
      bool commit) noexcept;

  [[nodiscard]] VulkanPqDiscardedPresentationRetirementStatus
  ProgressDiscardedPqPresentationForGeometrySupersession(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity,
      const KODI::VIDEO::VideoPresentationOutputIdentity& output,
      const KODI::VIDEO::VideoPresentationWorkTicket& workTicket,
      KODI::VIDEO::VideoPresentationOutputRetentionLeaseIdentity retentionLease) noexcept;
  [[nodiscard]] bool WasUnsubmittedPresentationRevokedFor(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity) const noexcept
  {
    return m_unsubmittedPresentationRevoked && m_supersededTargetGeneration == generation &&
           m_supersededTargetIdentity == identity;
  }
  [[nodiscard]] bool ProgressQuiesce() noexcept;
  [[nodiscard]] VulkanWaylandPresentReleaseStatus WaitForFinalShutdownPresentationRelease() noexcept;
  [[nodiscard]] bool HasOutstandingPresentationOwnership() const noexcept
  {
    return m_native.wayland && m_native.wayland->HasOutstandingPresentationOwnership();
  }
  [[nodiscard]] bool RequiresTerminalDirectWriteTeardown() const noexcept
  {
    return m_native.wayland && m_native.wayland->RequiresTerminalDirectWriteTeardown();
  }
  // A successful runtime quiesce is a latched proof about this runtime's generation-local work.
  // Later work by a successor sharing the Foundation cannot revoke that proof.
  [[nodiscard]] bool IsLocallyQuiescent() const noexcept { return m_quiescenceReached; }
  [[nodiscard]] const std::optional<VulkanRuntimeLocalQuiescenceCertificate>&
  LocalQuiescenceCertificate() const noexcept
  {
    return m_localQuiescenceCertificate;
  }
  //! Current shared-domain state. Required before destroying the Foundation/device, not for
  //! retiring generation-local resources after this runtime has already quiesced.
  [[nodiscard]] bool IsSharedFoundationQuiescent() const noexcept
  {
    return !Foundation() || Foundation()->IsQuiescent();
  }
  // Full current quiescence is intentionally stronger than the latched runtime-local proof.
  [[nodiscard]] bool IsQuiescent() const noexcept
  {
    return IsLocallyQuiescent() && IsSharedFoundationQuiescent();
  }
  [[nodiscard]] VulkanRuntimeOutstandingOwnership ObserveOutstandingOwnership() const noexcept;
  //! Owner-local scheduling observation of an accepted SDR composition/output operation.
  //! It never advances either executor or transfers ownership.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObservePendingSdrFrameCompletion() const noexcept;
  //! Observe accepted commands across the runtime's execution stages, independent of encoding.
  [[nodiscard]] std::optional<VulkanGpuCompletionDependency>
  ObservePendingExecutionCompletion() const noexcept;
  //! Observe an accepted submitted copy that has an independent settlement consumer.
  //! Acquired/contained/unsubmitted work is not an accepted copy dependency.
  [[nodiscard]] std::optional<VulkanCompletionToken>
  ObserveSubmittedNativePresentationCopyCompletion() const noexcept;
  //! The exact accepted direct-route handoff matching \p completion, with its presentation
  //! generation. The GPU-completion wake observes the command's undecorated marker; the direct
  //! route has no copy, so this is its settlement counterpart of the copy token above.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObserveSubmittedNativeDirectHandoffCompletion(
      const VulkanCompletionToken& completion) const noexcept;
  //! Translate the earliest accepted runtime command into its exact current SDR
  //! WSI copy token. The command token has no presentation-generation decoration.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObserveSubmittedSdrCopyForExecutionCompletion(
      const VulkanCompletionToken& completion) const noexcept;
  //! Observe a PQ copy's canonical accepted marker as its exact WSI completion token.
  //! The callback consumer additionally requires isolation from other accepted commands.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObserveSubmittedPqCopyForExecutionCompletion(
      const VulkanCompletionToken& completion, bool requireIsolation = false) const noexcept;
  //! Owner-only observation: the exact submitted SDR copy is the remaining frame
  //! execution obligation. The caller must independently qualify a callback wake.
  //! Accepts the canonical runtime command token, not the WSI-decorated token.
  [[nodiscard]] bool CanDeferSubmittedSdrCopyCompletion(
      const VulkanCompletionToken& completion) const noexcept;
  //! Qualify the exact accepted copy without sampling GPU completion.
  [[nodiscard]] std::optional<VulkanCompletionToken>
  ObserveSubmittedSdrCopyForDeferredSettlement() const noexcept;
  //! At callback delivery, a positive completion observation may justify a
  //! shared wait. Neither observation settles the copy or releases WSI ownership.
  [[nodiscard]] std::optional<VulkanCompletionToken>
  ObserveCompletedSubmittedSdrCopyForDeferredSettlement() const noexcept;
  //! Observe an accepted ordinary fused SDR output, without claiming publication or completion.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObserveOwnerPendingSdrOutput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! Observe an isolated, accepted source-bearing fused PQ output for its selected release.
  [[nodiscard]] std::optional<VulkanCompletionToken> ObserveOwnerPendingPqOutput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  //! Reserve the ordinary pending PQ identity through the same active-runtime gate used
  //! by owner scheduling. No completed publication or native permit is returned.
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationOutputIdentity>
  ReserveOwnerPendingPqPresentationIdentity(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) noexcept;
  //! Settle only an accepted native presentation copy after exact GPU completion.
  //! Does not acquire an image, issue a present, or prove compositor release/presentation.
  //! True means the existing transaction was serviced, not that every dependency is settled.
  [[nodiscard]] bool ReconcileCompletedNativePresentationCopy(
      const VulkanCompletionToken& completion) noexcept;
  //! Settle an already submitted PQ presentation exactly as ordinary native frame progress
  //! does, for an owner continuation that services its delivered callback without a frame
  //! pass. Grants nothing. True only when the graph was pending and is no longer pending.
  [[nodiscard]] bool ReconcileSubmittedPqPresentation() noexcept;
  //! The encoding-specific presentation graph must exist and have no pending native
  //! transaction before owner-side ordinary frame reconciliation. No WSI authority granted.
  [[nodiscard]] bool CanReconcileOwnerFramePresentation() const noexcept;
  //! Reconcile accepted ordinary frame execution after its exact completion. Owner only.
  //! No new frame admission, WSI acquisition or native presentation. Lifecycle and queued
  //! preparation remain separately qualified; publication can still await other dependencies.
  [[nodiscard]] std::optional<VulkanRuntimeFrameCoordinatorStatus>
  ReconcileCompletedFrameExecution(const VulkanCompletionToken& completion,
                                   uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  //! Reconcile one already accepted ordinary SDR video transaction after exact GPU completion.
  //! Owner thread only; callers must separately qualify the active controller and application
  //! work/deadline authority. No new source selection, graph admission or native presentation.
  //! A returned coordinator state is not permission to skip the next application pass.
  [[nodiscard]] std::optional<VulkanRuntimeFrameCoordinatorStatus>
  ReconcileCompletedSdrVideoForOwnerWait(const VulkanCompletionToken& completion,
                                        uint64_t diagnosticOpportunityIdentity = 0) noexcept;
  //! Reconcile one exact accepted ordinary frame at the qualified owner boundary. Only the
  //! existing source-correlated SDR continuation may request a downstream compatibility wait.
  [[nodiscard]] VulkanOwnerFrameProgress ProgressCompletedFrameForOwner(
      const VulkanCompletionToken& completion,
      std::optional<::VideoPictureIdentity> requiredSource = std::nullopt) noexcept;
  //! Admit fresh exact ordinary VIDEO_GUI work without broad runtime progression or WSI issue.
  //! The caller must first validate the current RenderManager ticket and physical target.
  [[nodiscard]] bool ProgressOwnerVideoComposition(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      std::optional<::VideoPictureIdentity> requiredSource = std::nullopt,
      bool selectedProgressiveSdrDependencyQualified = false,
      bool selectedContinuationOnly = false,
      bool exactFreshPqOnly = false) noexcept;
  //! Read-only exact baseline for ordinary owner wait admission, not native issue authority.
  [[nodiscard]] bool HasCurrentOwnerVideoComposition(
      const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& retainedQueued =
          std::nullopt) const noexcept;
  //! Exact observable state used to distinguish immediate drain progress from a wait dependency.
  [[nodiscard]] std::vector<uint64_t> ShutdownProgressSnapshot() const;
  [[nodiscard]] const VulkanRuntimeCapabilities& Capabilities() const noexcept
  {
    return m_capabilities;
  }
  [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }
  [[nodiscard]] VulkanCommandOrigin CommandOrigin() const noexcept
  {
    const auto* foundation = Foundation();
    return {m_ownerInstanceIdentity.value, m_generation,
            foundation ? foundation->Device().ExecutionContext()
                       : GraphicsExecutionContextIdentity{}, true};
  }
  [[nodiscard]] VulkanRuntimeCommandObservation ObserveRuntimeCommands() const noexcept
  {
    const auto* foundation = Foundation();
    return foundation ? foundation->Commands().ObserveRuntime(CommandOrigin())
                      : VulkanRuntimeCommandObservation{0, 0, 0, 1};
  }
  [[nodiscard]] bool HasOutstandingRuntimeCommandObligations() const noexcept
  {
    return !ObserveRuntimeCommands().IsLocallyComplete();
  }
  [[nodiscard]] std::optional<VulkanRuntimeLocalQuiescenceCertificate>
  ObserveLocalQuiescenceCertificate() const noexcept;
  [[nodiscard]] const std::optional<VulkanRuntimeRealizationKey>& RealizationKey() const noexcept
  {
    return m_realizationKey;
  }
  [[nodiscard]] const KODI::VIDEO::PresentationTargetIdentity&
  OutputPresentationTargetIdentity() const noexcept
  {
    return m_presentationTargetIdentity;
  }
  [[nodiscard]] uint64_t OutputPresentationTargetGeneration() const noexcept
  {
    return m_pendingPresentationGeneration;
  }
  [[nodiscard]] bool SetRealizationKey(VulkanRuntimeRealizationKey key) noexcept
  {
    if (!key.IsValid() || m_realizationKey ||
        (m_state != VulkanRuntimeState::UNINITIALIZED &&
         m_state != VulkanRuntimeState::PREPARING))
      return false;
    m_realizationKey = key;
    return true;
  }
  // Unique to this native bundle lifetime; paired with OutputResourceKind when reporting its
  // persistent target/surface owners. It is intentionally distinct from Runtime Generation().
  [[nodiscard]] KODI::VIDEO::OutputOwnerInstanceIdentity OwnerInstanceIdentity() const noexcept
  {
    return m_ownerInstanceIdentity;
  }
  [[nodiscard]] KODI::VIDEO::OutputActiveOwnerIdentity ActiveOutputOwnerIdentity() const noexcept
  {
    return m_activeOutputOwnerIdentity;
  }
  [[nodiscard]] bool SetActiveOutputOwnerIdentity(
      KODI::VIDEO::OutputActiveOwnerIdentity identity) noexcept
  {
    if (!identity.IsValid() || m_activeOutputOwnerIdentity.IsValid())
      return false;
    m_activeOutputOwnerIdentity = identity;
    return true;
  }
  [[nodiscard]] const std::optional<KODI::VIDEO::OutputTransitionCorrelation>&
  OutputTransitionProvenance() const noexcept
  {
    return m_outputTransitionCorrelation;
  }
  // Exact application request that caused this bundle to be built. This is
  // provenance for admission classification only; it grants neither execution
  // nor physical-presentation authority.
  [[nodiscard]] const std::optional<KODI::WINDOWING::RuntimeOutputRequest>&
  RuntimeOutputRequestProvenance() const noexcept
  {
    return m_runtimeOutputRequestProvenance;
  }
  [[nodiscard]] bool SetRuntimeOutputRequestProvenance(
      KODI::WINDOWING::RuntimeOutputRequest request) noexcept
  {
    if (!request.IsValid() || m_runtimeOutputRequestProvenance ||
        (m_state != VulkanRuntimeState::PREPARING && m_state != VulkanRuntimeState::READY))
      return false;
    m_runtimeOutputRequestProvenance = request;
    return true;
  }
  [[nodiscard]] const std::optional<VulkanNativeOutputPolicySnapshot>& OutputPolicy() const noexcept
  {
    return m_outputPolicy;
  }
  [[nodiscard]] const std::optional<KODI::VIDEO::OutputEnvironmentSnapshot>&
  OutputEnvironment() const noexcept
  {
    return m_outputEnvironment;
  }
  [[nodiscard]] bool SetOutputEnvironment(
      KODI::VIDEO::OutputEnvironmentSnapshot environment) noexcept
  {
    if (m_outputEnvironment ||
        (m_state != VulkanRuntimeState::PREPARING && m_state != VulkanRuntimeState::READY) ||
        !environment.Identity().IsValid() || !environment.HasAuthoritativeGuiFacts() ||
        !std::isfinite(*environment.guiReferenceWhiteNits))
      return false;
    m_outputEnvironment = std::move(environment);
    return true;
  }
  [[nodiscard]] bool SetOutputPolicy(VulkanNativeOutputPolicySnapshot policy) noexcept
  {
    if (!policy.IsValid() || m_outputPolicy ||
        (m_state != VulkanRuntimeState::PREPARING && m_state != VulkanRuntimeState::READY))
      return false;
    const auto intent = policy.MakeRealizationIntent();
    const auto domain = intent ? ResolveVulkanCompositionWorkingDomain(*intent)
                               : VulkanCompositionWorkingDomainResult{};
    if (!m_native.composition || !domain.IsValid() ||
        m_native.composition->WorkingDomain() != domain.domain)
      return false;
    m_outputPolicy = policy;
    return true;
  }
  [[nodiscard]] bool SetOutputTransitionProvenance(
      KODI::VIDEO::OutputTransitionCorrelation correlation) noexcept
  {
    if (!correlation.IsValid() || m_outputTransitionCorrelation ||
        (m_state != VulkanRuntimeState::PREPARING && m_state != VulkanRuntimeState::READY))
      return false;
    m_outputTransitionCorrelation = correlation;
    return true;
  }
  [[nodiscard]] bool HasNativeGraph() const noexcept
  {
    return m_nativeReady;
  }
  [[nodiscard]] bool IsVideoFrameExpected() const noexcept { return m_videoFrameExpected; }
  //! VIDEO_ONLY is a process-start diagnostic and applies only while a video participant is
  //! active. GUI_ONLY navigation remains unchanged before and after playback.
  [[nodiscard]] bool IsVideoOnlyDiagnosticActive() const noexcept;
  [[nodiscard]] bool HasPresentedVideoFrame() const noexcept
  {
    return m_presentedVideoFrame.has_value();
  }
  [[nodiscard]] std::optional<::VideoPictureIdentity> PresentedVideoSourceIdentity() const noexcept
  {
    return m_presentedVideoFrame
               ? std::optional<::VideoPictureIdentity>{m_presentedVideoFrame->source}
               : std::nullopt;
  }
  [[nodiscard]] std::optional<KODI::VIDEO::VideoPresentationWorkTicket>
  PresentedVideoWorkTicket() const noexcept
  {
    return m_presentedVideoFrame ? m_presentedVideoFrame->workTicket : std::nullopt;
  }
  [[nodiscard]] bool HasPresentedVideoFrameExact(
      const ::VideoPictureIdentity& source,
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept
  {
    return m_presentedVideoFrame && m_presentedVideoFrame->IsValid() &&
           m_presentedVideoFrame->source == source && m_presentedVideoFrame->workTicket == ticket;
  }
  [[nodiscard]] uint64_t SwapchainGeneration() const noexcept
  {
    return m_native.wayland ? m_native.wayland->Target().Identity().swapchainGeneration : 0;
  }
  [[nodiscard]] VulkanRuntimeGuiGraph* GuiGraph() noexcept { return m_native.gui.get(); }
  [[nodiscard]] const VulkanRuntimeGuiGraph* GuiGraph() const noexcept { return m_native.gui.get(); }
  [[nodiscard]] VulkanRuntimeVideoGraph* VideoGraph() noexcept { return m_native.video.get(); }
  [[nodiscard]] const VulkanRuntimeVideoGraph* VideoGraph() const noexcept
  {
    return m_native.video.get();
  }
  [[nodiscard]] VulkanRuntimeVideoGraph* VideoGraphForExecution() const noexcept
  {
    return m_videoExecutionGraph.load(std::memory_order_acquire);
  }
  [[nodiscard]] VulkanRuntimeWaylandTarget* WaylandTarget() noexcept { return m_native.wayland.get(); }
  [[nodiscard]] const VulkanRuntimeWaylandTarget* WaylandTarget() const noexcept
  {
    return m_native.wayland.get();
  }
  [[nodiscard]] VulkanRuntimeSdrOutputGraph* OutputGraph() noexcept { return m_native.output.get(); }
  [[nodiscard]] const VulkanRuntimeSdrOutputGraph* OutputGraph() const noexcept
  {
    return m_native.output.get();
  }
  [[nodiscard]] VulkanRuntimePqOutputGraph* PqOutputGraph() noexcept
  {
    return m_native.pqOutput.get();
  }
  [[nodiscard]] const VulkanRuntimePqOutputGraph* PqOutputGraph() const noexcept
  {
    return m_native.pqOutput.get();
  }
  [[nodiscard]] const std::shared_ptr<
      KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>&
  CandidateImageDescription() const noexcept
  {
    return m_candidateImageDescription;
  }
  //! Starts candidate-local Wayland image-description retirement without dropping its owner.
  [[nodiscard]] VulkanRuntimeCandidateImageDescriptionRetirementStatus
  ProgressCandidateImageDescriptionRetirement() noexcept;
  //! True only when this bundle's exact candidate owner has no physical resource or has an exact
  //! terminal completion record.
  [[nodiscard]] bool IsCandidateImageDescriptionRetirementTerminal() const noexcept;
  //! Progresses a quiescent failed candidate through owner retirement and bundle terminalization.
  //! COMPLETE means both runtime-owned graph resources are safe to release and the exact
  //! candidate image-description owner is absent or physically terminal.
  [[nodiscard]] VulkanRuntimeCandidateImageDescriptionRetirementStatus
  ProgressFailedCandidateRetirement() noexcept;
  [[nodiscard]] bool IsFailedCandidateTerminal() const noexcept;
  [[nodiscard]] bool PresentationCommitEntered() const noexcept
  {
    return m_presentationCommitEntered;
  }
  [[nodiscard]] bool UnpresentedCandidateRetirementAuthorized() const noexcept
  {
    return m_unpresentedCandidateRetirementAuthorized;
  }
  [[nodiscard]] const std::optional<VulkanRuntimePqOutputContract>& PqOutputContract() const noexcept
  {
    return m_pqOutputContract;
  }
  //! Immutable owner-thread preparation certificate for VideoPlayer. No live
  //! WaylandTarget reads, committed-swapchain claim or presentation permission.
  [[nodiscard]] const std::optional<VulkanGamescopePqPreparedVideoSignal>&
  PreparedGamescopePqVideoSignal() const noexcept
  {
    return m_preparedGamescopePqVideoSignal;
  }
  //! Stage 2D-C1 raw policy metadata snapshot. C2 must revalidate the output,
  //! convert this to VkHdrMetadataEXT and submit via the WSI-owned route.
  //! Its presence grants no presentation/promotion authority.
  [[nodiscard]] const std::optional<KODI::VIDEO::VideoStaticHdrMetadata>&
  PreparedGamescopePqStaticMetadata() const noexcept
  {
    return m_preparedGamescopePqStaticMetadata;
  }
  [[nodiscard]] const std::optional<VulkanGamescopePqSignalCertificate>&
  PreparedGamescopePqSignalCertificate() const noexcept
  {
    return m_preparedGamescopePqSignalCertificate;
  }
  [[nodiscard]] const VulkanOutputTransformContract& OutputTransform() const noexcept
  {
    return m_outputTransform;
  }
  [[nodiscard]] uint64_t OutputTransformGeneration() const noexcept
  {
    return m_outputTransformGeneration;
  }
  [[nodiscard]] uint64_t RealizationGeneration() const noexcept
  {
    return m_realizationGeneration;
  }
  [[nodiscard]] std::optional<float> GuiReferenceWhiteNits() const noexcept
  {
    return m_outputEnvironment && m_outputEnvironment->HasAuthoritativeGuiFacts()
               ? m_outputEnvironment->guiReferenceWhiteNits
               : std::nullopt;
  }
  [[nodiscard]] VulkanRuntimePresentationGraph* PresentationGraph() noexcept
  {
    return m_native.presentation.get();
  }
  [[nodiscard]] VulkanRuntimePqPresentationGraph* PqPresentationGraph() noexcept
  {
    return m_native.pqPresentation.get();
  }
  [[nodiscard]] const VulkanRuntimePqPresentationGraph* PqPresentationGraph() const noexcept
  {
    return m_native.pqPresentation.get();
  }
  [[nodiscard]] const VulkanRuntimePresentationGraph* PresentationGraph() const noexcept
  {
    return m_native.presentation.get();
  }
  [[nodiscard]] VulkanRuntimeCompositionGraph* CompositionGraph() noexcept
  {
    return m_native.composition.get();
  }
  [[nodiscard]] const VulkanRuntimeCompositionGraph* CompositionGraph() const noexcept
  {
    return m_native.composition.get();
  }
  [[nodiscard]] VulkanRuntimeFrameCoordinator* FrameCoordinator() noexcept
  {
    return m_frameCoordinator.get();
  }
  [[nodiscard]] const std::optional<VulkanOutputTargetHandle>&
  LastPresentedOutputForDiagnostics() const noexcept
  {
    return m_lastPresentedOutput;
  }
  [[nodiscard]] VIDEOPLAYER::RendererCreationContext RendererContext() const noexcept;
  void PublishRendererContext(CRenderManager& renderManager) const noexcept;
  void SetExecutionAuthority(
      const std::shared_ptr<VulkanRuntimeExecutionAuthority>& authority) noexcept
  {
    m_executionAuthority = authority;
  }
  void SetOutputOwnerBindingsPublished(bool published) noexcept
  {
    m_outputOwnerBindingsPublished = published;
  }
  [[nodiscard]] bool HasOutputOwnerBindingsPublished() const noexcept
  {
    return m_outputOwnerBindingsPublished;
  }
  //! Records that the output transition service committed abandonment of this runtime's exact
  //! post-execution activation. The commit already resolved the first-presentation feedback
  //! as not presented, restored the predecessor presentation target and terminalized the
  //! published SURFACE/RUNTIME_OUTPUT_TARGET bindings, so this runtime no longer publishes
  //! output owners and its entered presentation commit never became physical truth.
  void MarkPostExecutionActivationAbandoned() noexcept
  {
    m_postExecutionActivationAbandoned = true;
    m_outputOwnerBindingsPublished = false;
  }
  [[nodiscard]] bool PostExecutionActivationAbandoned() const noexcept
  {
    return m_postExecutionActivationAbandoned;
  }
  [[nodiscard]] bool IsCandidateVideoExecutionReady() const noexcept
  {
    return m_candidateVideoExecutionReady;
  }
  //! Candidate execution may prepare exact offscreen video output before WSI activation.
  //! This validates the prospective surface contract without granting presentation authority.
  [[nodiscard]] std::string_view PrePresentationSdrVideoOutputBlocker() const noexcept
  {
    if (m_state != VulkanRuntimeState::PREPARING) return "candidate_state_not_preparing";
    if (!m_nativeReady) return "native_graph_not_ready";
    if (!m_outputPrepared) return "output_not_prepared";
    if (!m_native.video) return "video_graph_absent";
    if (!m_native.output) return "sdr_output_graph_absent";
    if (!m_native.composition) return "composition_graph_absent";
    if (!m_native.wayland) return "wayland_graph_absent";
    if (!m_native.wayland->IsCoreReady()) return "wayland_core_not_ready";
    if (m_native.wayland->Target().IsReady()) return "physical_wayland_target_already_ready";
    if (m_native.presentation) return "presentation_graph_already_created";
    if (m_presentationCommitEntered) return "presentation_commit_already_entered";
    if (!m_outputPolicy) return "output_policy_absent";
    if (!m_outputPolicy->IsValid()) return "output_policy_invalid";
    if (m_outputPolicy->encoding != KODI::VIDEO::OutputSurfaceEncoding::SDR)
      return "output_policy_encoding_not_sdr";
    if (m_outputPolicy->outputPrimaries != KODI::VIDEO::OutputColorPrimaries::BT709)
      return "output_policy_primaries_not_bt709";
    if (!m_outputEnvironment) return "output_environment_absent";
    if (!m_outputEnvironment->Identity().IsValid()) return "output_environment_identity_invalid";
    if (!m_outputEnvironment->HasAuthoritativeGuiFacts())
      return "output_environment_gui_facts_not_authoritative";
    if (!m_presentationTargetIdentity.IsValid()) return "prospective_target_identity_invalid";
    if (m_pendingPresentationGeneration == 0) return "pending_presentation_generation_zero";
    if (!m_realizationKey) return "realization_key_absent";
    if (!m_realizationKey->IsValid()) return "realization_key_invalid";
    if (!m_outputTransform.IsValid()) return "output_transform_invalid";
    const auto* const preparation = m_outputTransform.nativeSdrVideoPreparation
                                       ? &*m_outputTransform.nativeSdrVideoPreparation
                                       : nullptr;
    const auto& transformRequest = m_outputTransform.runtimeOutputRequest;
    const auto& ownerRequest = m_runtimeOutputRequestProvenance;
    const bool exactNativeSdrPreparation =
        preparation && transformRequest && transformRequest->IsValid() && ownerRequest &&
        *ownerRequest == *transformRequest;
    // Only the native SDR preparation route qualifies a candidate for pre-presentation SDR
    // video output. A collector SDR VIDEO_GUI candidate (runtime output request without a
    // preparation intent) must not take video execution: it has no route that opens and
    // completes its transition, so frames it renders could never be shown.
    if (!exactNativeSdrPreparation)
      return "sdr_video_output_contract_unqualified";

    const auto& request = *transformRequest;
    const auto& geometry = m_native.wayland->Geometry();
    const auto& surfaceFacts = m_native.wayland->SurfaceFacts();
    const auto* const surfaceOwner = m_native.wayland->SurfaceOwner();
    const auto& wayland = m_native.wayland->Realization();
    const auto& output = m_native.output->Realization();
    const auto& wg = wayland.generations;
    const auto& og = output.generations;
    const KODI::VIDEO::OutputPolicyGenerationIdentity policyIdentity{
        m_outputPolicy->authorityIdentity, m_outputPolicy->generation};

    if (!preparation->IsValid()) return "native_sdr_preparation_invalid";
    if (preparation->outputPolicy != policyIdentity)
      return "preparation_policy_identity_mismatch";
    if (preparation->presentationGeneration.value != m_pendingPresentationGeneration)
      return "preparation_target_generation_mismatch";
    if (preparation->presentationIdentity != m_presentationTargetIdentity)
      return "preparation_target_identity_mismatch";
    if (preparation->presentationIdentity.surface != m_presentationTargetIdentity.surface)
      return "preparation_surface_identity_mismatch";
    if (preparation->presentationIdentity.drawable != m_presentationTargetIdentity.drawable)
      return "preparation_drawable_identity_mismatch";
    if (request.domain != KODI::WINDOWING::RuntimeOutputDomain::SDR)
      return "runtime_request_domain_not_sdr";
    if (request.participants != KODI::WINDOWING::RuntimeOutputParticipants::VIDEO_GUI)
      return "runtime_request_participants_not_video_gui";
    if (m_realizationKey->surface != m_presentationTargetIdentity.surface)
      return "realization_surface_identity_mismatch";
    // RealizationKey::presentation is the native Wayland geometry generation. The pending
    // generation is a VIDEO presentation-target generation nominated by PTA; these authorities
    // advance independently. SnapshotMatchesRuntime validates the former against the native
    // snapshot, while the preparation contract below validates the latter against the candidate.
    if (m_realizationKey->drawable != m_presentationTargetIdentity.drawable)
      return "realization_drawable_identity_mismatch";
    if (!surfaceOwner) return "surface_owner_absent";
    if (surfaceOwner->SurfaceIdentity() != m_presentationTargetIdentity.surface)
      return "surface_owner_identity_mismatch";
    if (!geometry.IsValid()) return "surface_geometry_invalid";
    if (!geometry.generation) return "surface_generation_absent";
    if (!geometry.drawableGeneration) return "drawable_generation_absent";
    if (*geometry.drawableGeneration != m_presentationTargetIdentity.drawable)
      return "drawable_generation_mismatch";
    if (!surfaceFacts.IsValid()) return "surface_facts_invalid";
    if (surfaceFacts.generation != geometry.generation->value)
      return "surface_facts_generation_mismatch";

    if (wayland.format != output.format) return "wayland_output_format_mismatch";
    if (wayland.colorSpace != output.colorSpace) return "wayland_output_colorspace_mismatch";
    if (wayland.storagePrecision != output.storagePrecision)
      return "wayland_output_storage_precision_mismatch";
    if (wayland.channelDepth != output.channelDepth) return "wayland_output_channel_depth_mismatch";
    if (wayland.surfaceEncoding != output.surfaceEncoding)
      return "wayland_output_surface_encoding_mismatch";
    if (wayland.primaries != output.primaries) return "wayland_output_primaries_mismatch";
    if (wayland.transfer != output.transfer) return "wayland_output_transfer_mismatch";
    if (wayland.sdrPixelTransfer != output.sdrPixelTransfer)
      return "wayland_output_sdr_pixel_transfer_mismatch";
    if (wayland.range != output.range) return "wayland_output_range_mismatch";
    if (wayland.sdrReferenceWhiteNits != output.sdrReferenceWhiteNits)
      return "wayland_output_sdr_white_mismatch";
    if (wayland.minimumLuminanceNits != output.minimumLuminanceNits)
      return "wayland_output_minimum_luminance_mismatch";
    if (wayland.peakLuminanceNits != output.peakLuminanceNits)
      return "wayland_output_peak_luminance_mismatch";
    if (wayland.luminanceSource != output.luminanceSource)
      return "wayland_output_luminance_source_mismatch";
    if (wayland.executionContext != output.executionContext)
      return "wayland_output_execution_context_mismatch";
    if (wayland.transferOwner != output.transferOwner)
      return "wayland_output_transfer_owner_mismatch";
    if (wayland.rangeOwner != output.rangeOwner) return "wayland_output_range_owner_mismatch";
    if (wayland.quantisationOwner != output.quantisationOwner)
      return "wayland_output_quantisation_owner_mismatch";
    if (wayland.ditherPolicy != output.ditherPolicy) return "wayland_output_dither_policy_mismatch";
    if (wayland.semanticAuthority != output.semanticAuthority)
      return "wayland_output_semantic_authority_mismatch";
    if (wayland.wsiColorAuthority != output.wsiColorAuthority)
      return "wayland_output_wsi_color_authority_mismatch";
    if (wayland.explicitTransfer != output.explicitTransfer)
      return "wayland_output_explicit_transfer_mismatch";
    if (wayland.explicitRange != output.explicitRange)
      return "wayland_output_explicit_range_mismatch";
    if (wayland.opaqueAlpha != output.opaqueAlpha) return "wayland_output_alpha_contract_mismatch";
    if (wg.policyRendererGeneration != og.policyRendererGeneration)
      return "policy_renderer_generation_mismatch";
    if (wg.policyDisplayGeneration != og.policyDisplayGeneration)
      return "policy_display_generation_mismatch";
    if (wg.policySettingsGeneration != og.policySettingsGeneration)
      return "policy_settings_generation_mismatch";
    if (wg.surfaceAdapterGeneration != og.surfaceAdapterGeneration)
      return "surface_adapter_generation_mismatch";
    if (wg.metadataAdapterGeneration != og.metadataAdapterGeneration)
      return "metadata_adapter_generation_mismatch";
    if (wg.metadataPreparedResourceGeneration != og.metadataPreparedResourceGeneration)
      return "metadata_resource_generation_mismatch";
    if (wg.renderTargetAdapterGeneration != og.renderTargetAdapterGeneration)
      return "render_target_adapter_generation_mismatch";
    if (wg.executionContextGeneration != og.executionContextGeneration)
      return "execution_context_generation_mismatch";
    if (wg.guiAdapterGeneration != og.guiAdapterGeneration)
      return "gui_adapter_generation_mismatch";
    if (wg.guiPreparedResourceGeneration != og.guiPreparedResourceGeneration)
      return "gui_resource_generation_mismatch";
    if (wayland.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR)
      return "wayland_surface_encoding_not_sdr";
    if (wayland.primaries != KODI::VIDEO::OutputColorPrimaries::BT709)
      return "wayland_primaries_not_bt709";
    if (wayland.transfer != KODI::VIDEO::OutputColorTransfer::SDR)
      return "wayland_transfer_not_sdr";
    if (m_outputTransform.surfaceEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR)
      return "transform_surface_encoding_not_sdr";
    if (m_outputTransform.primaries != KODI::VIDEO::OutputColorPrimaries::BT709)
      return "transform_primaries_not_bt709";
    if (m_outputTransform.transfer != KODI::VIDEO::OutputColorTransfer::SDR)
      return "transform_transfer_not_sdr";
    if (m_outputTransform.encoding != KODI::VIDEO::OutputEncoding::SDR_BT709)
      return "transform_encoding_not_sdr_bt709";
    if (!m_outputEnvironment->range || m_outputTransform.range != *m_outputEnvironment->range)
      return "transform_environment_range_mismatch";
    if (!m_outputEnvironment->guiReferenceWhiteNits ||
        m_outputTransform.sdrReferenceWhiteNits != *m_outputEnvironment->guiReferenceWhiteNits)
      return "transform_environment_reference_white_mismatch";
    if (m_presentationTargetIdentity.output.surfaceEncoding !=
            KODI::VIDEO::OutputSurfaceEncoding::SDR ||
        m_presentationTargetIdentity.output.primaries !=
            KODI::VIDEO::OutputColorPrimaries::BT709 ||
        m_presentationTargetIdentity.output.transfer != KODI::VIDEO::OutputColorTransfer::SDR ||
        m_presentationTargetIdentity.output.range != *m_outputEnvironment->range ||
        m_presentationTargetIdentity.output.targetEncoding !=
            KODI::VIDEO::OutputEncoding::SDR_BT709)
      return "prospective_target_output_contract_mismatch";
    if (m_native.output->ExecutionContext() != m_native.composition->ExecutionContext())
      return "output_composition_execution_context_mismatch";
    if (!m_native.wayland->PresentationFormatContract())
      return "presentation_format_contract_absent";
    if (!m_native.wayland->PresentationFormatContract()->IsValidFor(wayland.format,
                                                                     wayland.colorSpace))
      return "presentation_format_contract_mismatch";
    return {};
  }
  [[nodiscard]] bool HasQualifiedPrePresentationSdrVideoOutput() const noexcept
  {
    return PrePresentationSdrVideoOutputBlocker().empty();
  }
  //! A prepared PQ candidate may execute its exact first VIDEO_GUI frame before physical
  //! activation. Its packed output is independent of the later WSI swapchain, but still needs a
  //! nonzero, reserved realization identity for publication and exact retention.
  [[nodiscard]] bool HasQualifiedPrePresentationPqVideoOutput() const noexcept
  {
    if (!IsPreparedWithoutPresentation() || !m_native.video || !m_native.composition ||
        !m_native.pqOutput || !m_native.pqPresentation || !m_outputPolicy ||
        !m_pqOutputContract || !m_realizationKey || !m_realizationKey->IsValid() ||
        !m_outputTransform.IsValid() || m_outputTransformGeneration == 0 ||
        m_pendingPresentationGeneration == 0 || !m_presentationTargetIdentity.IsValid())
      return false;

    const auto expectedIntent = m_outputPolicy->MakeRealizationIntent();
    const auto& contract = *m_pqOutputContract;
    const auto& target = m_presentationTargetIdentity;
    const auto extent = m_native.pqOutput->Extent();
    const auto compositionContext = m_native.composition->ExecutionContext();
    return expectedIntent && contract.IsValid() && contract.intent == *expectedIntent &&
           m_outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
           m_outputPolicy->outputPrimaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           contract.candidate == m_ownerInstanceIdentity &&
           contract.outputPoolGeneration == m_outputTransformGeneration &&
           contract.input.executionContext == compositionContext &&
           contract.input.workingDomain.mode == VulkanCompositionWorkingMode::HDR_LINEAR_BT2020 &&
           contract.input.extent.width == extent.width &&
           contract.input.extent.height == extent.height &&
           m_native.pqOutput->CandidateIdentity() == m_ownerInstanceIdentity &&
           m_native.pqOutput->RuntimeGeneration() == m_generation &&
           m_native.pqOutput->ExecutionContext() == compositionContext &&
           m_native.pqOutput->Format() == contract.outputFormat && extent.width != 0 &&
           extent.height != 0 && m_outputTransform.surfaceEncoding ==
                                     KODI::VIDEO::OutputSurfaceEncoding::PQ &&
           m_outputTransform.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           m_outputTransform.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
           m_outputTransform.encoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
           m_outputTransform.channelDepth == contract.channelDepth &&
           m_outputTransform.outputWidth == extent.width &&
           m_outputTransform.outputHeight == extent.height &&
           target.output.surfaceEncoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
           target.output.primaries == KODI::VIDEO::OutputColorPrimaries::BT2020 &&
           target.output.transfer == KODI::VIDEO::OutputColorTransfer::PQ &&
           target.output.targetEncoding == KODI::VIDEO::OutputEncoding::PQ_BT2020 &&
           m_realizationKey->surface == target.surface &&
           m_realizationKey->drawable == target.drawable;
  }
  // Before WSI activation, a candidate's exact output carries a reserved identity that cannot
  // alias a physical swapchain generation. Native swapchain creation rejects this value.
  static constexpr uint64_t PRE_PRESENTATION_OUTPUT_REALIZATION_GENERATION =
      std::numeric_limits<uint64_t>::max();
  // Keep the route-specific name for existing SDR consumers and regressions.
  static constexpr uint64_t PRE_PRESENTATION_SDR_REALIZATION_GENERATION =
      PRE_PRESENTATION_OUTPUT_REALIZATION_GENERATION;
  [[nodiscard]] uint64_t OutputRealizationGenerationForExecution() const noexcept
  {
    if (m_realizationGeneration != 0)
      return m_realizationGeneration;
    return HasQualifiedPrePresentationSdrVideoOutput() ||
                   HasQualifiedPrePresentationPqVideoOutput()
               ? PRE_PRESENTATION_OUTPUT_REALIZATION_GENERATION
               : 0;
  }
  void LogPrePresentationSdrVideoOutputBlocker(uint64_t recipeRevision,
                                               uint64_t stagedRecipeRevision,
                                               bool stale,
                                               bool executionPublished) const noexcept;
  [[nodiscard]] bool RequiresCandidateVideoExecution() const noexcept
  {
    const bool candidateState =
        m_state == VulkanRuntimeState::PREPARING ||
        (m_state == VulkanRuntimeState::READY && m_candidateFirstVideoFrame.has_value());
    const bool realizedSdrOutputPath =
        m_state == VulkanRuntimeState::READY && m_realizationGeneration != 0 &&
        m_native.wayland && m_native.wayland->Target().IsReady() && m_native.presentation;
    return candidateState && m_nativeReady && m_native.video && m_outputPolicy &&
           ((m_outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::PQ &&
             m_native.pqOutput && m_native.pqPresentation) ||
            (m_outputPolicy->encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
             (HasQualifiedPrePresentationSdrVideoOutput() ||
              (m_candidateFirstVideoFrame && realizedSdrOutputPath))));
  }
  // Retain only the first input of an unfinished candidate transaction.
  // An armed or physically active runtime must not acquire a second
  // source-lifetime pin after the first output has been retained.
  [[nodiscard]] bool NeedsCandidateFirstVideoInputRetention() const noexcept
  {
    return RequiresCandidateVideoExecution() &&
           !m_candidateFirstVideoOutputRetained &&
           !m_candidateFirstVideoFrame;
  }
  void ProgressCandidateVideoExecution() noexcept;
  [[nodiscard]] bool HasCompletedPqOutputForPresentation() const noexcept;
  [[nodiscard]] bool HasCompletedVideoPqOutputForPresentation() const noexcept;
  [[nodiscard]] bool HasCompletedSdrOutputForPresentation() const noexcept;
  [[nodiscard]] bool HasCompletedVideoSdrOutputForPresentation() const noexcept;
  //! Ordinary completed SDR publication; observation grants neither a read lease nor issue authority.
  [[nodiscard]] std::optional<VulkanHeldVideoOutputIdentity> ObserveOwnerSdrVideoOutput(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket) const noexcept;
  [[nodiscard]] const VulkanCompletedSdrOutput* CompletedVideoSdrOutputForPresentation() const noexcept;
  //! The candidate's exact first realized SDR output. The read lease pins the original
  //! publication so activation sealing cannot drift to a later completed output.
  [[nodiscard]] const VulkanCompletedSdrOutput* CandidateFirstVideoSdrOutput() const noexcept
  {
    return m_candidateFirstVideoSdrOutputReadLease &&
                   m_candidateFirstVideoSdrOutputReadLease->IsValid()
               ? m_candidateFirstVideoSdrOutput
               : nullptr;
  }

  void SetCallbacks(Callbacks callbacks) noexcept { m_callbacks = callbacks; }
  [[nodiscard]] bool MarkReady(VulkanRuntimeCapabilities capabilities) noexcept;
  [[nodiscard]] bool Activate() noexcept;
  [[nodiscard]] VulkanRuntimeOutputRealizationResult RealizeOutput(
      const OutputRealizationInput& input) noexcept;
  [[nodiscard]] VulkanRuntimeOutputRealizationResult PrepareOutput(
      const OutputRealizationInput& input) noexcept;
  [[nodiscard]] VulkanRuntimeOutputRealizationResult CommitPresentation(
      VulkanRuntimeBundle* predecessor,
      bool predecessorSurfaceDestructionAuthorized = false,
      const VulkanRuntimeWaylandTarget::GamescopePqAuthorityRefresh& refreshGamescopeAuthority =
          {}) noexcept;
  [[nodiscard]] VulkanRuntimeVideoGraphAttachResult AttachVideoGraph(
      const VulkanLibplaceboProducerBundleRequest& request) noexcept;
  //! Roll back a newly attached, not-yet-used video graph during admission.
  [[nodiscard]] bool DetachVideoGraph() noexcept;
  [[nodiscard]] bool SetPresentedVideoFrame(
      bool videoExpected,
      std::optional<VulkanRuntimeFrameInput::VideoFrame> videoFrame) noexcept;
  [[nodiscard]] const KODI::VIDEO::VideoPresentationCandidateInputRetentionLease*
  CandidateFirstVideoInputRetentionLease() const noexcept
  {
    return m_candidateFirstVideoFrame && m_candidateFirstVideoFrame->candidateInputRetentionLease
               ? &*m_candidateFirstVideoFrame->candidateInputRetentionLease
               : nullptr;
  }
  [[nodiscard]] bool ReleaseCandidateFirstVideoInputRetentionLease(
      const KODI::VIDEO::VideoPresentationWorkTicket& ticket,
      KODI::VIDEO::VideoPresentationCandidateInputRetentionLeaseIdentity identity) noexcept;
  //! Preserve the first candidate VIDEO_GUI input/output pair until its completed output has
  //! moved into candidate-owned presentation storage.
  void RetainCandidateFirstVideoOutput() noexcept;
  void SetVideoPresentationOutputDisposition(
      std::optional<KODI::VIDEO::VideoPresentationOutputDisposition> disposition) noexcept
  {
    m_videoPresentationOutputDisposition = std::move(disposition);
  }
  [[nodiscard]] bool BeginFrame() noexcept;
  [[nodiscard]] bool EndFrame() noexcept;
  //! Observation belongs to this exact progression call and runtime, never a wait permit.
  struct NativeVideoAdmissionObservation
  {
    uint64_t runtimeOwner{};
    uint64_t runtimeGeneration{};
    VulkanNativeProgressOrigin origin{VulkanNativeProgressOrigin::UNSPECIFIED};
    uint64_t diagnosticOpportunityIdentity{};
    VulkanVideoAdmissionObservation admission;
  };

  //! Progresses existing work and publishes completed output, but never initiates SDR WSI
  //! presentation. The legacy return is false; target-qualified PresentRender owns admission.
  bool ProgressNativeFrameWork(
      VulkanNativeProgressOrigin origin = VulkanNativeProgressOrigin::UNSPECIFIED,
      uint64_t diagnosticOpportunityIdentity = 0,
      NativeVideoAdmissionObservation* admission = nullptr) noexcept;
  //! Performs one nonblocking completion observation for exact active NORMAL SDR GUI-only work.
  //! Does not admit work or touch WSI; PresentRender retains callback and native-issue authority.
  [[nodiscard]] std::optional<VulkanRuntimeFrameCoordinatorStatus>
  ReconcilePendingGuiOnlySdrForPresentRender(uint64_t diagnosticOpportunityIdentity) noexcept;
  //! Settle an already-submitted ordinary GUI-only PQ transaction, without advancing producers,
  //! admitting a replacement composition or invoking native presentation.
  [[nodiscard]] std::optional<VulkanRuntimeFrameCoordinatorStatus>
  ReconcilePendingGuiOnlyPqForPresentRender(uint64_t diagnosticOpportunityIdentity) noexcept;
  //! Candidate-only completion observation/adoption. The caller must supply the exact
  //! currently claimed FPA binding; these methods never create that authority.
  [[nodiscard]] std::optional<VulkanRuntimeFrameCoordinatorStatus>
  ObserveFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding,
      uint64_t diagnosticOpportunityIdentity) noexcept;
  //! Read-only exact qualification for transferring this runtime's completed ordinary SDR
  //! output into the first-candidate publication.
  [[nodiscard]] bool CanAdoptPublishedFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding) const noexcept;
  //! Read-only presentation readiness after exact candidate ownership has been established.
  [[nodiscard]] bool IsFirstCandidateGuiOnlySdrOutputReady(
      const VulkanFirstCandidateSdrBinding& binding) const noexcept;
  [[nodiscard]] bool AdoptPublishedFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding) noexcept;
  [[nodiscard]] bool CancelFirstCandidateGuiOnlySdr(
      const VulkanFirstCandidateSdrBinding& binding) noexcept;
  //! Drain only already-accepted owner work while an ACTIVE runtime's video participant detaches.
  void ProgressNativeVideoGraphDetach() noexcept;
  [[nodiscard]] VulkanNativeFrameProgressResult PresentCompletedNativeFrame(
      uint64_t presentationFeedbackId = 0) noexcept;
  //! Present only as the exact owner resolved for the shared ACTIVE presentation target. This
  //! may submit already-completed output while general runtime execution is quiescing/quiescent.
  [[nodiscard]] VulkanNativeFrameProgressResult PresentCompletedOutputForPresentationTarget(
      const KODI::VIDEO::PresentationTargetGeneration& generation,
      const KODI::VIDEO::PresentationTargetIdentity& identity,
      uint64_t presentationFeedbackId = 0,
      std::optional<KODI::VIDEO::VideoPresentationPermit> permit = {},
      KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks = {},
      uint64_t diagnosticOpportunityIdentity = 0,
      const VulkanFirstCandidateSdrBinding* firstCandidateSdrBinding = nullptr,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {},
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforePqNativePresent = {},
      const VulkanWaylandNativeFeedbackOwner& feedbackOwner = {},
      bool ordinaryGuiPresentation = false,
      bool nativeGuiPresentation = false) noexcept;
  //! The Wayland owner grants this scope only around normal base-render progression.
  void SetNativeGuiAdmissionScope(bool allowed) noexcept { m_nativeGuiAdmissionScope = allowed; }
  [[nodiscard]] bool HasReadyNativeGuiDemand() const noexcept;
  [[nodiscard]] bool IsCurrentOrdinaryGuiDemandSettled() const noexcept;
  [[nodiscard]] bool ObserveOrdinaryGuiPresentationFeedback(
      uint64_t feedbackId, const KODI::WINDOWING::PresentationSurfaceIdentity& surface,
      bool presented) noexcept;
  void Present(bool rendered, bool videoLayer) noexcept;
  [[nodiscard]] bool Reset(int width, int height) noexcept;
  [[nodiscard]] bool ReleaseRetiredOutputTarget(bool waitForFinalShutdown = false) noexcept;
  [[nodiscard]] bool ReleaseRetiredWaylandTarget() noexcept;
  [[nodiscard]] bool DestroyWaylandTargetForFinalShutdown(
      const VulkanTerminalDeviceTeardownAuthority& authority) noexcept;
  //! Final-use-only cleanup after exact device-idle/device-lost authority. This does not mark
  //! the runtime quiescent or recycle command slots; it releases generation-local owners so the
  //! Foundation can consume terminal authority and destroy the device.
  [[nodiscard]] bool FinalizeForTerminalShutdown(
      const VulkanTerminalDeviceTeardownAuthority& authority) noexcept;
  [[nodiscard]] bool IsFinalShutdownTerminal() const noexcept
  {
    return m_finalShutdownTerminal;
  }
  [[nodiscard]] bool BeginRetire() noexcept;
  [[nodiscard]] bool FinishRetire() noexcept;

private:
  void ReleaseCandidateFirstVideoSdrOutputPin() noexcept;
  friend class VulkanRuntimeExecutionAuthority;
  friend class VulkanRuntimeGenerationController;
  friend class TEST::VulkanRuntimeBundleTestAccess;
  friend class TEST::VulkanRuntimeGenerationControllerTestAccess;
  friend class KODI::WINDOWING::WAYLAND::CWinSystemWaylandVulkan;

  void ReconcilePendingSdrPresentation(VulkanSdrWaylandPresentationCoordinator& presentation,
                                       uint64_t diagnosticOpportunityIdentity) noexcept;
  void ReconcilePendingPqPresentation() noexcept;

  //! Acquire a storage pin before returning the graph pointer. expectedGraph, when supplied,
  //! must be the exact graph already protected by another pin (for example the output ack).
  [[nodiscard]] VulkanRuntimeVideoGraph* AcquireVideoGraphStoragePin(
      const VulkanRuntimeVideoGraph* expectedGraph = nullptr) noexcept;
  void ReleaseVideoGraphStoragePin() noexcept;

  //! After an exact source-less GUI_ONLY PQ publication was accepted by native presentation,
  //! offer the newly available publication slot to the existing coordinator once. This does
  //! not reconcile/poll asynchronous work and is called only by the steady-state,
  //! target-qualified Wayland presenter.
  [[nodiscard]] VulkanRuntimeFrameCoordinatorStatus
  ProgressGuiOnlyCompositionAfterPqTake(const VulkanOutputTargetHandle& submittedHandle,
                                        uint64_t publicationGeneration,
                                        uint64_t presentationGeneration,
                                        const KODI::VIDEO::PresentationTargetIdentity& target,
                                        uint64_t diagnosticOpportunityIdentity) noexcept;

  //! Begin replacement quiescence only for the exact ACTIVE predecessor named by the
  //! controller's immutable physical-activation plan. This is the sole path that may carry
  //! completed GUI content across local quiescence for successor first presentation.
  [[nodiscard]] bool BeginQuiesceForPhysicalReplacement(
      const KODI::VIDEO::PhysicalActivationRuntimeIdentity& predecessorRuntime,
      const KODI::VIDEO::PresentationTargetUseCorrelation& predecessorTarget) noexcept;

  //! Release the exact completed GUI lease retained by local quiescence. Called
  //! only after the controller consumes matching successor PRESENTED evidence.
  [[nodiscard]] bool ReleaseRetainedGuiContentAfterPresentedSuccessor() noexcept;

  class MovableVideoGraphPointer
  {
  public:
    MovableVideoGraphPointer() = default;
    MovableVideoGraphPointer(const MovableVideoGraphPointer&) = delete;
    MovableVideoGraphPointer& operator=(const MovableVideoGraphPointer&) = delete;
    MovableVideoGraphPointer(MovableVideoGraphPointer&& other) noexcept
      : m_value{other.m_value.exchange(nullptr, std::memory_order_acq_rel)}
    {
    }
    MovableVideoGraphPointer& operator=(MovableVideoGraphPointer&& other) noexcept
    {
      if (this != &other)
        m_value.store(other.m_value.exchange(nullptr, std::memory_order_acq_rel),
                      std::memory_order_release);
      return *this;
    }
    [[nodiscard]] VulkanRuntimeVideoGraph* load(std::memory_order order) const noexcept
    {
      return m_value.load(order);
    }
    void store(VulkanRuntimeVideoGraph* value, std::memory_order order) noexcept
    {
      m_value.store(value, order);
    }

  private:
    std::atomic<VulkanRuntimeVideoGraph*> m_value{};
  };

  enum class NativeFrameProgressMode
  {
    NORMAL,
    DRAIN,
    VIDEO_GRAPH_DETACH_DRAIN,
    CANDIDATE_EXECUTION,
    PRESENTATION_OWNER,
  };
  [[nodiscard]] VulkanRuntimeFrameInput MakeRuntimeFrameInput() const;
  [[nodiscard]] bool CanRouteNativeGui() const noexcept;
  //! Launch configuration for the direct native GUI route (KODI_VULKAN_F15_DIRECT_GUI=1),
  //! read once. Its GUI recording backpressure is part of that route, not a separate option.
  [[nodiscard]] static bool IsNativeGuiRouteRequested() noexcept;
  [[nodiscard]] VulkanNativeFrameProgressResult PresentOrdinaryNativeGui(
      uint64_t feedbackId, uint64_t diagnosticOpportunityIdentity,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>& beforeNativePresent,
      const VulkanWaylandNativeFeedbackOwner& feedbackOwner) noexcept;

  struct VideoGuiCompositionDiagnosticState
  {
    uint8_t phase{0xff};
    int coordinatorState{-1};
    int compositionExecutorState{-1};
    int outputExecutorState{-1};
    int operationResult{-1};
    uint64_t frameEpoch{};
    uint64_t frameSequence{};
    uint64_t frameTimeline{};
    uint64_t compositionEpoch{};
    uint64_t compositionSequence{};
    uint64_t compositionTimeline{};
    uint64_t frameHandleGeneration{};
    uint64_t frameTargetGeneration{};
    uint64_t outputTargetGeneration{};
    uint64_t outputSlotGeneration{};
    uint64_t outputImageIndex{};
    uint64_t completionValue{};

    bool operator==(const VideoGuiCompositionDiagnosticState&) const = default;
  };
  bool ProgressNativeFrameWork(
      NativeFrameProgressMode mode,
      VulkanNativeProgressOrigin origin = VulkanNativeProgressOrigin::UNSPECIFIED,
      uint64_t diagnosticOpportunityIdentity = 0,
      NativeVideoAdmissionObservation* admission = nullptr) noexcept;
  void LogVideoGuiCompositionState(uint8_t phase,
                                   int operationResult = -1,
                                   const VideoPictureIdentity* compositionSource = nullptr) noexcept;
  VulkanNativeFrameProgressResult PresentCompletedNativeFrame(
      NativeFrameProgressMode mode,
      uint64_t presentationFeedbackId = 0,
      std::optional<KODI::VIDEO::VideoPresentationPermit> permit = {},
      KODI::VIDEO::VideoPresentationPermitCallbacks permitCallbacks = {},
      uint64_t diagnosticOpportunityIdentity = 0,
      VulkanCompletedSdrOutputPublication* candidateSdrPublication = nullptr,
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforeNativePresent = {},
      const std::function<bool(const VulkanWaylandPresentOperationIdentity&)>&
          beforePqNativePresent = {},
      const VulkanWaylandNativeFeedbackOwner& feedbackOwner = {}) noexcept;
  VulkanNativeFrameProgressResult ProgressNativeFrame(NativeFrameProgressMode mode) noexcept;
  VulkanRuntimeState m_state{VulkanRuntimeState::UNINITIALIZED};
  bool m_quiescenceReached{};
  bool m_physicalSuccessorGuiHandoffAuthorized{};
  bool m_finalShutdownGuiRetirementAuthorized{};
  // Diagnostic-only signature for the last observed QUIESCING predicate set. This suppresses
  // repeated owner-loop logging without caching or changing any lifetime authority.
  std::vector<uint64_t> m_lastQuiescenceProgressDiagnostic;
  std::optional<VulkanRuntimeLocalQuiescenceCertificate> m_localQuiescenceCertificate;
  VulkanRuntimeCapabilities m_capabilities;
  Callbacks m_callbacks;
  uint64_t m_generation{1};
  KODI::VIDEO::OutputOwnerInstanceIdentity m_ownerInstanceIdentity;
  KODI::VIDEO::OutputActiveOwnerIdentity m_activeOutputOwnerIdentity;
  std::optional<KODI::VIDEO::OutputTransitionCorrelation> m_outputTransitionCorrelation;
  std::optional<KODI::WINDOWING::RuntimeOutputRequest> m_runtimeOutputRequestProvenance;
  std::optional<VulkanNativeOutputPolicySnapshot> m_outputPolicy;
  std::weak_ptr<VulkanRuntimeExecutionAuthority> m_executionAuthority;
  std::optional<KODI::VIDEO::OutputEnvironmentSnapshot> m_outputEnvironment;
  std::optional<VulkanRuntimeRealizationKey> m_realizationKey;
  bool m_nativeReady{};
  bool m_finalShutdownTerminal{};
  bool m_activationPrepared{};
  bool m_outputPrepared{};
  bool m_guiInitialContentComplete{};
  bool m_guiInitialContentRequiredLogged{};
  int m_guiInitialContentLastWait{-1};
  bool m_guiOnlyCompositionSubmittedLogged{};
  bool m_nativeGuiAdmissionScope{};
  bool m_nativeGuiRouteDisabled{};
  bool m_nativePresentationSubmittedLogged{};
  bool m_obsoleteCompletionDrainedLogged{};
  bool m_obsoleteCompositionSuppressedLogged{};
  bool m_obsoleteGuiContentReleased{};
  bool m_unpresentedCandidateRetirementAuthorized{};
  bool m_postExecutionActivationAbandoned{};
  std::optional<KODI::VIDEO::PresentationTargetGeneration> m_supersededTargetGeneration;
  std::optional<KODI::VIDEO::PresentationTargetIdentity> m_supersededTargetIdentity;
  uint64_t m_supersededGuiPoolGeneration{};
  bool m_candidateVideoExecutionReady{};
  std::optional<VideoPictureIdentity> m_sealedFirstCandidateCompositionSource;
  bool m_outputOwnerBindingsPublished{};
  uint64_t m_pendingPresentationGeneration{};
  VulkanWaylandPresentationNativeApi m_pendingPresentationApi{};
  VkSwapchainKHR m_pendingOldSwapchain{VK_NULL_HANDLE};
  uint64_t m_pendingSwapchainGeneration{};
  NativeGraphSet m_native;
  MovableVideoGraphPointer m_videoExecutionGraph;
  // Serializes raw graph-pointer acquisition with unique_ptr detachment. Pins only cover scoped
  // CPU admission/submission; producer/GPU ownership remains under the graph's existing contract.
  mutable std::mutex m_videoGraphStorageMutex;
  size_t m_videoGraphStoragePins{};
  bool m_videoGraphDetachPending{};
  // Declared after m_native so this candidate-scoped Wayland resource retires before the
  // candidate's other runtime graph owners are destroyed.
  std::shared_ptr<KODI::WINDOWING::WAYLAND::CWaylandCandidateImageDescriptionOwner>
      m_candidateImageDescription;
  // Admission closure is permanent for this exact owner-executor lifetime. Cache it so a
  // non-progressable candidate does not repeatedly submit an impossible retirement request.
  bool m_candidateImageDescriptionAdmissionClosed{};
  std::unique_ptr<VulkanRuntimeFrameCoordinator> m_frameCoordinator;
  bool m_videoFrameExpected{};
  bool m_videoDiagnosticModeRecorded{};
  std::optional<VulkanRuntimeFrameInput::VideoFrame> m_presentedVideoFrame;
  void ReleaseQuiescentCandidateVideoInputRetention() noexcept;
  std::optional<VulkanRuntimeFrameInput::VideoFrame> m_candidateFirstVideoFrame;
  bool m_candidateFirstVideoOutputRetained{};
  std::optional<VulkanCompletedSdrOutputReadLease> m_candidateFirstVideoSdrOutputReadLease;
  const VulkanCompletedSdrOutput* m_candidateFirstVideoSdrOutput{};
  std::optional<KODI::VIDEO::VideoPresentationOutputDisposition>
      m_videoPresentationOutputDisposition;
  VulkanOutputTransformContract m_outputTransform;
  KODI::VIDEO::PresentationTargetIdentity m_presentationTargetIdentity;
  uint64_t m_outputTransformGeneration{};
  uint64_t m_realizationGeneration{};
  std::optional<VulkanOutputTargetHandle> m_lastPresentedOutput;
  bool m_unsubmittedPresentationRevoked{};
  uint64_t m_nextOutputPoolGeneration{1};
  std::optional<VulkanRuntimePqOutputContract> m_pqOutputContract;
  // Set once during owner-thread preparation; thereafter read-only for this
  // runtime lifetime so the video thread cannot race live surface refreshes.
  std::optional<VulkanGamescopePqPreparedVideoSignal> m_preparedGamescopePqVideoSignal;
  std::optional<KODI::VIDEO::VideoStaticHdrMetadata> m_preparedGamescopePqStaticMetadata;
  std::optional<VulkanGamescopePqSignalCertificate> m_preparedGamescopePqSignalCertificate;
  bool m_presentationCommitEntered{};
  VideoGuiCompositionDiagnosticState m_lastVideoGuiCompositionDiagnostic;
};

} // namespace KODI::RENDERING::VULKAN
