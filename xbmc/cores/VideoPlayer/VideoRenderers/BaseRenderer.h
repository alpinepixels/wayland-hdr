/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"
#include "cores/VideoPlayer/ImportedVideoRepresentation.h"
#include "cores/VideoPlayer/PresentationTargetRealization.h"

#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoPresentationGeometry.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "windowing/RuntimeOutputRequest.h"

#include "DebugInfo.h"
#include "RenderInfo.h"
#include "VideoShaders/ShaderFormats.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/DVDCodecs/Video/SourceContributorIdentity.h"
#include "RenderFrameHandle.h"
#include "RenderFlushRequest.h"
#include "utils/Geometry.h"
#include <functional>
#include <memory>
#include <optional>

#include <utility>
#include <vector>

namespace KODI::VIDEO
{
struct OutputImageDescriptionContract;
}

#define MAX_FIELDS 3
#define NUM_BUFFERS 8

class CSetting;
struct IntegerSettingOption;

/*!\brief RenderManager-owned proof that one presentation remains drawable.
 *
 * This carries scheduling authority only.  It does not describe physical
 * output mode or completion, and a renderer must revalidate it immediately
 * before issuing its native presenter draw.
 */
struct RendererPresentationAuthorization
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererExecutionGeneration{};
  std::optional<KODI::VIDEO::PresentationTargetUseCorrelation> targetUse;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return identity.IsPresentationAdmissible() && handle.HasGeneration() && handle.index >= 0 &&
           rendererExecutionGeneration != 0;
  }
};

// Value-only evidence from a qualified renderer preparation. These flags do
// not authorize presentation; RenderManager still validates the exact
// identity, handle and renderer generation before consuming them.
struct RendererDolbyExecutionObservation
{
  bool doviDescriptionAttached{false};
  bool baseResourceAttached{false};
  bool enhancementResourceAttached{false};
  bool nlqActive{false};
  bool renderSubmitted{false};
  // Exact-work libplacebo input witness, not source metadata, native presentation,
  // or pixel-level proof. nullopt means no qualified completed-render observation.
  // true: repr.dovi was attached; false: the completed render had no repr.dovi.
  std::optional<bool> qualifiedRpuRenderInputAttached;
};

struct RendererDolbyEnhancementObservation
{
  SourceContributorIdentity contributor;
  RenderFrameHandle handle;
  uint64_t rendererExecutionGeneration{0};
  KODI::VIDEO::VideoImportedRepresentation representation;
};

class IRendererPresentationAuthorizationValidator
{
public:
  virtual ~IRendererPresentationAuthorizationValidator() = default;
  [[nodiscard]] virtual bool IsCurrent(
      const RendererPresentationAuthorization& authorization) const = 0;
};

// Exact generation-qualified physical completion result.
//
// Only RELEASED normally establishes terminal physical completion for the
// requested handle. All other results retain logical ownership until exact
// completion can be established independently.
// Progress of one successor-ticket re-execution of an already-executed picture.
enum class RendererProcessingReexecutionStatus
{
  // The renderer still owns the exact request; observe again on a later owner pass.
  PENDING,
  // The successor ticket's completed output is published and presentable.
  PUBLISHED,
  // The renderer does not hold (or no longer holds) the request; abandon the successor.
  NOT_PENDING,
};

enum class RendererReleaseStatus
{
  // The exact handle still owns physical renderer/backend resources.
  PENDING,

  // A synchronous CPU-side graph transaction currently prevents a release
  // attempt. No physical completion was observed; retain and retry this exact
  // handle through the existing retirement owner.
  PENDING_OPERATION,

  // All physical use belonging to the exact handle has completed.
  RELEASED,

  // The handle is structurally valid, but its generation does not match the
  // renderer's current resource generation for that slot.
  STALE_HANDLE,

  // The handle itself is structurally invalid, for example because its slot
  // index is invalid or its generation is zero.
  INVALID_HANDLE,

  // Physical work was expected for the exact handle, but its synchronization
  // primitive is missing, invalid, generation-mismatched, or otherwise cannot
  // establish terminal completion. This is not equivalent to RELEASED.
  SYNC_ERROR,

  // The backend could not inspect or release the exact resource for another
  // reason. This is not terminal completion.
  BACKEND_ERROR,
};

// Exact acknowledgement of a logical retirement notification.
//
// This result revokes or confirms renderer-local presentation authority only.
// It is never physical completion evidence and must never by itself authorize
// RenderManager to reuse an underlying backend resource.
enum class RendererRetirementNotificationStatus
{
  ACCEPTED,
  ALREADY_RETIRING,
  OPERATION_BUSY,
  STALE_HANDLE,
  MISSING_HANDLE,
  INVALID_HANDLE,
  CONTEXT_UNAVAILABLE,
  BACKEND_ERROR,
};

// Typed acknowledgement that terminal renderer-owned physical dependencies
// were transferred to an external lifetime owner before renderer destruction.
//
// This is not frame completion evidence, does not authorize RenderManager slot
// reuse, and must never synthesize backend completion.
enum class RendererTerminalPhysicalOwnershipTransferStatus
{
  NOT_REQUIRED,
  TRANSFERRED,
  ALREADY_TRANSFERRED,
  UNSUPPORTED,
  STALE_CONTEXT,
  CONTEXT_UNAVAILABLE,
  RETENTION_REJECTED,
  BACKEND_ERROR,
};

// Value-only diagnostic snapshot of renderer-local physical ownership.
struct RendererPhysicalResourceDiagnostic
{
  int role{-1};
  bool hasPrimaryHandle{false};
  RenderFrameHandle primaryHandle;
  uint64_t auxiliaryResourceId{0};
  uint64_t auxiliaryLifetimeGeneration{0};
  int state{-1};
  size_t outstandingWorkCount{0};
  size_t renderWorkCount{0};
  size_t importedImageCount{0};
  bool hasImporter{false};
  int importerKind{-1};
  uint32_t activeBorrows{0};
  bool retirementRequested{false};
};

struct RendererPhysicalSlotDiagnostic
{
  size_t slotIndex{0};
  uint64_t slotGeneration{0};
  int state{-1};
  VideoPictureIdentity presentationIdentity;
  RenderFrameHandle primaryHandle;
  uint64_t contextGeneration{0};
  std::vector<RendererPhysicalResourceDiagnostic> resources;
};

struct RendererPhysicalTargetDiagnostic
{
  bool present{false};
  int lifecycle{-1};
  uint32_t borrowCount{0};
  uint32_t outstandingUseCount{0};
  uint32_t pendingPresenterUseCount{0};
  uint32_t renderUseRecordCount{0};
  bool hasCurrentContent{false};
  int currentContentLifecycle{-1};
  int currentContentPhysicalCompletion{-1};

  [[nodiscard]] bool HasUnresolved() const
  {
    return borrowCount != 0 || outstandingUseCount != 0 ||
           pendingPresenterUseCount != 0 ||
           (hasCurrentContent && currentContentPhysicalCompletion != 2);
  }
};

struct RendererPhysicalCompletionDiagnostic
{
  bool present{false};
  uint32_t capacity{0};
  uint32_t activeReservations{0};
  uint32_t attachedPending{0};
  uint32_t contained{0};

  [[nodiscard]] bool HasUnresolved() const
  {
    return activeReservations != 0 || attachedPending != 0 || contained != 0;
  }
};

struct RendererPhysicalOwnershipCensus
{
  bool supported{false};
  bool available{false};
  uint64_t rendererExecutionGeneration{0};
  std::vector<RendererPhysicalSlotDiagnostic> slots;
  RendererPhysicalTargetDiagnostic target;
  RendererPhysicalCompletionDiagnostic completion;

  [[nodiscard]] bool HasUnresolved() const
  {
    return !slots.empty() || target.HasUnresolved() || completion.HasUnresolved();
  }

  [[nodiscard]] bool IsQuiescent() const
  {
    return supported && available && !HasUnresolved();
  }
};

struct RendererFlushSlotDisposition
{
  int index = -1;
  uint64_t generation = 0;

  // Physical allocation disposition only. These flags never preserve
  // RenderManager logical presentation ownership.
  bool bufferPreserved = false;
  bool texturePreserved = false;
  bool mappingPreserved = false;

  // Exact generation-qualified physical release state.
  RendererReleaseStatus releaseStatus{RendererReleaseStatus::PENDING};

  // True only when the renderer retained responsibility and sufficient
  // exact-handle state to establish terminal completion asynchronously.
  bool asynchronousRetirementAccepted = false;
};

struct RendererFlushResult
{
  // Physical allocation reuse only. This never preserves logical ownership.
  bool buffersPreserved = false;

  // Backend-global state is diagnostic only and is never sufficient to
  // complete a generation-qualified retiring lifetime.
  bool gpuIdle = false;

  // Operation-wide backend failure not attributable solely to one slot.
  bool backendError = false;

  std::vector<RendererFlushSlotDisposition> slots;
};


// Describes why an exact generation-qualified frame lifetime has permanently
// lost presentation authorisation. Retirement is logical only: it does not
// imply that backend resources are physically complete or reusable.
enum class RendererRetirementReason
{
  NONE,
  SUBMISSION_REJECTED,
  SUBMISSION_COMMIT_FAILED,
  SUBMISSION_OVERTAKEN,
  PRESENTATION_SUPERSEDED,
  FRAME_REALIZATION_FAILED,
  SCHEDULER_DROPPED,
  BUFFER_STARVATION,
  TIMELINE_INVALIDATION,
  PRESENTATION_RESET,
  RENDERER_RECONFIGURE,
  SHUTDOWN,
  OWNERSHIP_CONTAINMENT,
};

enum class RendererSubmissionStatus
{
  ACCEPTED,
  RETRY_LATER,
  OPERATION_BUSY,
  INVALID_HANDLE,
  UNSUPPORTED_RESOURCE,
  STALE_HANDLE,
  BACKEND_ERROR,
};

// Describes ownership of the submitted frame lifetime when
// SubmitVideoPicture() returns.
//
// CALLER_RETAINED:
//   The backend holds no resource reference or generation-qualified slot
//   ownership for the submitted frame.
//
// BACKEND_RETAINED:
//   The backend may retain the submitted frame lifetime. The exact handle
//   must remain authoritative until backend release is reconciled.
enum class RendererSubmissionDisposition
{
  CALLER_RETAINED,
  BACKEND_RETAINED,
};

// A pre-submission observation only. UNKNOWN means the backend has no
// authoritative capacity query; it must not be treated as AVAILABLE.
enum class RendererSubmissionCapacity
{
  UNKNOWN,
  AVAILABLE,
  BLOCKED, //!< Capacity unavailable; the existing bounded wait remains applicable.
  //! Stronger contract: all transitions out of this exact blocked state, including
  //! cancellation or demotion to ordinary BLOCKED, independently wake WaitForBuffer.
  //! Do not report this from a backend until those release paths are qualified.
  BLOCKED_EVENT_DRIVEN,
};

inline constexpr bool IsRendererSubmissionCapacityBlocked(RendererSubmissionCapacity capacity)
{
  return capacity == RendererSubmissionCapacity::BLOCKED ||
         capacity == RendererSubmissionCapacity::BLOCKED_EVENT_DRIVEN;
}

// Exact acknowledgement of the manager-owned renderer execution lifetime.
// This is a publication/lifecycle result only; it is never GPU completion
// evidence and contains no backend-native context or synchronization object.
enum class RendererExecutionBindStatus
{
  ACCEPTED,
  STALE_CONTEXT,
  CONTAINED,
  BACKEND_LOST,
};

struct RendererExecutionBindResult
{
  uint64_t generation{};
  RendererExecutionBindStatus status{RendererExecutionBindStatus::CONTAINED};

  [[nodiscard]] bool IsAccepted() const
  {
    return generation != 0 && status == RendererExecutionBindStatus::ACCEPTED;
  }
};

// Owner-produced evidence that the exact frame was accepted by a configured
// renderer graph. This records graph execution submission only; it does not
// claim GPU completion, compositor presentation, or physical output.
struct RendererGraphExecutionObservation
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererExecutionGeneration{};
  uint64_t runtimeGeneration{};
  uint64_t executionContextGeneration{};
  uint64_t deviceIdentity{};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return identity.IsPresentationAdmissible() && handle.HasGeneration() &&
           rendererExecutionGeneration != 0 && runtimeGeneration != 0 &&
           executionContextGeneration != 0 && deviceIdentity != 0;
  }

  [[nodiscard]] bool Matches(const VideoPictureIdentity& expectedIdentity,
                             const RenderFrameHandle& expectedHandle,
                             uint64_t expectedRendererGeneration) const noexcept
  {
    return IsStructurallyValid() && identity == expectedIdentity && handle == expectedHandle &&
           rendererExecutionGeneration == expectedRendererGeneration;
  }
};

struct RendererSubmissionResult
{
  RendererSubmissionResult() = default;
  RendererSubmissionResult(
      RendererSubmissionStatus submissionStatus,
      RendererSubmissionDisposition submissionDisposition,
      std::optional<RendererGraphExecutionObservation> graphExecutionObservation = std::nullopt)
    : status(submissionStatus),
      disposition(submissionDisposition),
      graphExecution(std::move(graphExecutionObservation))
  {
  }

  RendererSubmissionStatus status{RendererSubmissionStatus::BACKEND_ERROR};

  // Conservative by default: an incompletely initialized result must never
  // authorize the caller to free a lifetime the backend may still retain.
  RendererSubmissionDisposition disposition{
      RendererSubmissionDisposition::BACKEND_RETAINED};

  // Optional exact graph-submission evidence. Only a renderer owner that
  // completed its graph submission may populate this field.
  std::optional<RendererGraphExecutionObservation> graphExecution;
};

enum class RendererFrameRealizationStatus
{
  NOT_REPORTED,
  PRE_GPU_FAILURE,
  IMPORTED_REPRESENTATION_PUBLISHED,
};

enum class RendererFrameRealizationFailureReason
{
  NONE,
  UNSUPPORTED_SOURCE,
  IMPORT_FAILED,
  IMPORTED_LAYOUT_INVALID,
  IMPORT_PUBLICATION_FAILED,
  // Diagnostic-only: no importer or native render issue occurred. The
  // frozen-output presenter remains active, while RenderManager retires this
  // exact ordinary frame through its existing pre-GPU path.
  DIAGNOSTIC_RENDER_SUPPRESSED,
};

struct RendererPresentationDrawObservation
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererExecutionGeneration{0};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return identity.IsPresentationAdmissible() && handle.HasGeneration() &&
           rendererExecutionGeneration != 0;
  }
};

// Backend-neutral reason why this candidate realization route failed.
//
// This is deliberately not decoded-image semantic authority. Failure of a
// producer, transport, interoperability or backend route does not imply that
// the decoded format itself is unsupported.
enum class RendererRouteFailureReason
{
  NONE,
  IMPORT_ROUTE_UNAVAILABLE,
  PRODUCER_RESOURCE_UNSUPPORTED,
  PRODUCER_READINESS_FAILED,
  TRANSPORT_FAILED,
  INTEROPERABILITY_UNAVAILABLE,
  BACKEND_UNAVAILABLE,
  BACKEND_RESOURCE_UNSUPPORTED,
  BACKEND_REALIZATION_FAILED,
  EXECUTION_REVOKED,
  TRANSIENT_UNAVAILABLE,
  INTERNAL_ERROR,
};

// Backend-neutral family of the candidate image-realization route.
//
// This is not source-format truth and does not identify a decoder vendor,
// transport API, graphics API or physical GPU.
enum class RendererRealizationRouteKind
{
  NONE,
  HOST_PLANES,
  EXTERNAL_RESOURCE,
};

// Which presentation resource failed realization.
//
// AUXILIARY deliberately says nothing about Dolby Vision or any other
// codec-specific layering model.
enum class RendererRealizationResourceRole
{
  NONE,
  PRIMARY,
  AUXILIARY,
};


struct RendererFrameRealizationResult
{
  RendererFrameRealizationStatus status{RendererFrameRealizationStatus::NOT_REPORTED};
  RendererFrameRealizationFailureReason reason{RendererFrameRealizationFailureReason::NONE};
  RendererRouteFailureReason routeFailure{RendererRouteFailureReason::NONE};
  RendererRealizationRouteKind routeKind{RendererRealizationRouteKind::NONE};
  RendererRealizationResourceRole resourceRole{RendererRealizationResourceRole::NONE};
  RenderFrameHandle handle;
  VideoPictureIdentity identity;
  uint64_t rendererExecutionGeneration{};
  std::optional<KODI::VIDEO::VideoImportedRepresentationObservation>
      importedRepresentation;
  std::optional<KODI::VIDEO::VideoRenderTargetFormat> processingTarget;
  std::optional<RendererPresentationDrawObservation> presentationDraw;
  std::optional<RendererDolbyEnhancementObservation>
      enhancementImportedRepresentation;
  std::optional<RendererDolbyExecutionObservation> dolbyExecution;

  [[nodiscard]] bool IsPreGpuFailure() const
  {
    return status == RendererFrameRealizationStatus::PRE_GPU_FAILURE &&
           reason != RendererFrameRealizationFailureReason::NONE &&
           handle.HasGeneration() && identity.IsPresentationAdmissible();
  }

  [[nodiscard]] bool HasRouteFailure() const
  {
    return IsPreGpuFailure() &&
           routeFailure != RendererRouteFailureReason::NONE &&
           resourceRole != RendererRealizationResourceRole::NONE;
  }

  [[nodiscard]] bool HasImportedRepresentation() const noexcept
  {
    return status == RendererFrameRealizationStatus::IMPORTED_REPRESENTATION_PUBLISHED &&
           importedRepresentation && importedRepresentation->IsStructurallyValid() &&
           importedRepresentation->identity.epoch == identity.epoch &&
           importedRepresentation->identity.sequence == identity.sequence &&
           importedRepresentation->identity.timelineGeneration == identity.timelineGeneration &&
           importedRepresentation->handle == handle &&
           importedRepresentation->rendererExecutionGeneration == rendererExecutionGeneration;
  }

  [[nodiscard]] bool HasPresentationDraw() const noexcept
  {
    return presentationDraw && presentationDraw->IsValid() &&
           presentationDraw->identity.epoch == identity.epoch &&
           presentationDraw->identity.sequence == identity.sequence &&
           presentationDraw->identity.timelineGeneration == identity.timelineGeneration &&
           presentationDraw->handle == handle &&
           presentationDraw->rendererExecutionGeneration == rendererExecutionGeneration;
  }

  static RendererFrameRealizationResult ImportedRepresentationPublished(
      const KODI::VIDEO::VideoImportedRepresentationObservation& observation)
  {
    RendererFrameRealizationResult result;
    result.status = RendererFrameRealizationStatus::IMPORTED_REPRESENTATION_PUBLISHED;
    result.handle = observation.handle;
    result.identity = observation.identity;
    result.rendererExecutionGeneration = observation.rendererExecutionGeneration;
    result.importedRepresentation = observation;
    return result;
  }

  static RendererFrameRealizationResult PreGpuFailure(
      const RenderFrameHandle& failedHandle,
      const VideoPictureIdentity& failedIdentity,
      RendererFrameRealizationFailureReason failureReason,
      RendererRouteFailureReason routeFailureReason,
      RendererRealizationRouteKind failedRouteKind,
      RendererRealizationResourceRole failedResourceRole)
  {
    RendererFrameRealizationResult result;
    result.status = RendererFrameRealizationStatus::PRE_GPU_FAILURE;
    result.reason = failureReason;
    result.routeFailure = routeFailureReason;
    result.routeKind = failedRouteKind;
    result.resourceRole = failedResourceRole;
    result.handle = failedHandle;
    result.identity = failedIdentity;
    return result;
  }

  // Compatibility construction for ownership-focused callers that do not
  // classify route policy. No route evidence is invented at this boundary.
  static RendererFrameRealizationResult PreGpuFailure(
      const RenderFrameHandle& failedHandle,
      const VideoPictureIdentity& failedIdentity,
      RendererFrameRealizationFailureReason failureReason)
  {
    return PreGpuFailure(
        failedHandle,
        failedIdentity,
        failureReason,
        RendererRouteFailureReason::NONE,
        RendererRealizationRouteKind::NONE,
        RendererRealizationResourceRole::NONE);
  }
};

enum EFIELDSYNC
{
  FS_NONE,
  FS_TOP,
  FS_BOT
};

// Render Methods
enum RenderMethods
{
  RENDER_METHOD_AUTO     = 0,
  RENDER_METHOD_GLSL,
  RENDER_METHOD_SOFTWARE,
  RENDER_METHOD_D3D_PS,
  RENDER_METHOD_DXVA,
  RENDER_METHOD_LIBPLACEBO,
  RENDER_METHOD_STANDALONE_LIBPLACEBO,
  RENDER_OVERLAYS        = 99   // to retain compatibility
};

struct VideoPicture;

namespace KODI::RENDERING::CAPTURE
{
struct CaptureSpec;
struct CaptureResult;
} // namespace KODI::RENDERING::CAPTURE

class CRenderCapture;

class CBaseRenderer
{
public:
  CBaseRenderer();
  virtual ~CBaseRenderer();

  // Player functions
  virtual bool Configure(const VideoPicture &picture, float fps, unsigned int orientation) = 0;
  virtual bool IsConfigured() = 0;
  virtual void AddVideoPicture(const VideoPicture &picture, int index) = 0;
  virtual void AddVideoPicture(const VideoPicture& picture,
                               int index,
                               uint64_t /*generation*/)
  {
    AddVideoPicture(picture, index);
  }
  virtual void AddVideoPicture(const VideoPicture& picture,
                               const RenderFrameHandle& handle)
  {
    AddVideoPicture(picture, handle.index, handle.generation);
  }
  /*!
   * \brief RenderManager ownership-lock renderer contract.
   *
   * Methods explicitly identified as bounded ownership queries may be called
   * while CRenderManager holds presentation ownership state.
   *
   * Bounded ownership queries must complete without waiting for GPU, decoder,
   * display or worker-thread completion; must not synchronously call back into
   * CRenderManager; must not acquire a lock whose owner may require
   * RenderManager ownership state; and must not mutate backend ownership.
   *
   * Submission, logical-retirement, and ownership-release operations are
   * external backend operations. RenderManager must invoke them without holding
   * m_statelock, m_presentlock or m_datalock, and must apply returned results
   * only after exact-handle revalidation.
   */
  virtual RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle)
  {
    AddVideoPicture(picture, handle);
    return {RendererSubmissionStatus::ACCEPTED,
            RendererSubmissionDisposition::BACKEND_RETAINED};
  }
  virtual RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::VideoColorRenderRequest& /*colorRequest*/)
  {
    // A qualified request cannot be represented by the legacy submission
    // overload. Derived renderers must opt in explicitly and retain/execute
    // the immutable request; direct submission remains the two-argument path.
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  // The modern execution transport carries either S08 DIRECT authority or
  // the existing immutable COLOR_PROCESSOR request. Legacy renderers retain
  // their direct path through this compatibility adapter; standalone
  // libplacebo overrides it and never relies on the two-argument route.
  virtual RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::QualifiedVideoExecution& execution)
  {
    if (const auto* direct = execution.DirectAuthorization())
    {
      if (!direct->IsGenerationQualified() || direct->handle != handle ||
          !picture.identity.IsValid() || direct->identity.epoch != picture.identity.epoch ||
          direct->identity.sequence != picture.identity.sequence ||
          direct->identity.timelineGeneration != picture.identity.timelineGeneration)
      {
        return {RendererSubmissionStatus::STALE_HANDLE,
                RendererSubmissionDisposition::CALLER_RETAINED};
      }
      return SubmitVideoPicture(picture, handle);
    }
    if (const auto* process = execution.ProcessRequest())
      return SubmitVideoPicture(picture, handle, *process);
    return {RendererSubmissionStatus::UNSUPPORTED_RESOURCE,
            RendererSubmissionDisposition::CALLER_RETAINED};
  }
  // Backend lifetime context is consumed only by the submission associated with the exact
  // admission. Backends that do not need one retain their existing submission behaviour.
  virtual RendererSubmissionResult SubmitVideoPicture(
      const VideoPicture& picture,
      const RenderFrameHandle& handle,
      const KODI::VIDEO::QualifiedVideoExecution& execution,
      KODI::VIDEO::RendererQualifiedExecutionAdmission admission)
  {
    static_cast<void>(admission);
    return SubmitVideoPicture(picture, handle, execution);
  }
  // Re-execute the exact picture already executed for handle under predecessor, with only its
  // processing preferences replaced, as the RenderManager-issued successor ticket. The renderer
  // re-executes from the resources it already retains for handle; it never re-acquires the
  // decoded picture. Renderers without that capability decline.
  virtual bool RequestProcessingReexecution(
      const RenderFrameHandle& /*handle*/,
      const KODI::VIDEO::VideoPresentationWorkTicket& /*predecessor*/,
      const KODI::VIDEO::VideoPresentationWorkTicket& /*successor*/,
      const KODI::VIDEO::VideoProcessingColorState& /*processing*/)
  {
    return false;
  }
  virtual RendererProcessingReexecutionStatus ObserveProcessingReexecution(
      const RenderFrameHandle& /*handle*/,
      const KODI::VIDEO::VideoPresentationWorkTicket& /*successor*/)
  {
    return RendererProcessingReexecutionStatus::NOT_PENDING;
  }
  // After RenderManager promoted successor, retire the outputs it superseded for handle.
  virtual void RetireSupersededProcessingOutputs(
      const RenderFrameHandle& /*handle*/,
      const KODI::VIDEO::VideoPresentationWorkTicket& /*successor*/)
  {
  }
  // RenderManager supplies the current decoded-source lifetime independently
  // of presentation selection. Backends may use it to validate asynchronous
  // completion after a seek while presentation still names an older frame.
  virtual void SetCurrentSourceLifetimeAuthority(
      const VideoSourceLifetimeIdentity& /*lifetime*/) noexcept
  {
  }
  virtual KODI::VIDEO::RendererQualifiedExecutionCapability
  GetQualifiedExecutionCapability() const
  {
    return {};
  }
  virtual KODI::VIDEO::RendererQualifiedExecutionClass GetQualifiedExecutionClass() const
  {
    // The base class supplies only the legacy direct submission contract.
    // Qualified callers must opt in at a concrete backend.
    return KODI::VIDEO::RendererQualifiedExecutionClass::DIRECT_ONLY;
  }
  virtual KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::VideoColorRenderRequest& colorRequest) const
  {
    if (GetQualifiedExecutionClass() !=
        KODI::VIDEO::RendererQualifiedExecutionClass::MODERN_QUALIFIED_EXECUTOR)
    {
      return KODI::VIDEO::RejectRendererQualifiedExecution(
          colorRequest,
          KODI::VIDEO::RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
    }
    return KODI::VIDEO::AdmitRendererQualifiedExecution(colorRequest,
                                                         GetQualifiedExecutionCapability());
  }
  virtual KODI::VIDEO::RendererQualifiedExecutionAdmission AdmitQualifiedExecution(
      const KODI::VIDEO::QualifiedVideoExecution& execution) const
  {
    if (execution.DirectAuthorization())
      return KODI::VIDEO::AdmitDirectVideoExecution(execution);
    if (const auto* process = execution.ProcessRequest())
      return AdmitQualifiedExecution(*process);
    return KODI::VIDEO::RejectQualifiedVideoExecution(
        execution, KODI::VIDEO::RendererQualifiedExecutionRejection::INVALID_REQUEST);
  }
  // Bounded ownership query; see the RenderManager ownership-lock contract above.
  virtual RendererSubmissionCapacity GetSubmissionCapacity() const
  {
    return RendererSubmissionCapacity::UNKNOWN;
  }
  // A prospective output can refine the hint without authorizing execution or hiding
  // a different output's runtime transition. Legacy backends retain their existing query.
  virtual RendererSubmissionCapacity GetSubmissionCapacityForOutput(
      const KODI::VIDEO::VideoOutputColorState& /*output*/) const
  {
    return GetSubmissionCapacity();
  }

protected:
  // Bound once per renderer instance by CRenderManager's lifecycle owner.
  // Derived backends may validate it but cannot advance or select it.
  [[nodiscard]] uint64_t GetRendererExecutionGeneration() const noexcept
  {
    return m_rendererExecutionGeneration;
  }

  // CRenderManager is the sole allocator and invokes this only after the
  // candidate has completed Configure(). Existing renderers intentionally
  // need not observe the acknowledgement and retain ACCEPTED behavior.
  [[nodiscard]] virtual RendererExecutionBindStatus OnRendererExecutionGenerationBound(
      uint64_t /*generation*/) noexcept
  {
    return RendererExecutionBindStatus::ACCEPTED;
  }

  //! CRenderManager calls this only after publishing the configured renderer owner.
  virtual void OnRendererExecutionGenerationPublished() noexcept {}

private:
  friend class CRenderManager;

  [[nodiscard]] RendererExecutionBindResult BindRendererExecutionGeneration(uint64_t generation) noexcept
  {
    if (generation == 0 || m_rendererExecutionGeneration != 0)
      return {generation, RendererExecutionBindStatus::CONTAINED};

    m_rendererExecutionGeneration = generation;
    return {generation, OnRendererExecutionGenerationBound(generation)};
  }

  uint64_t m_rendererExecutionGeneration{0};

public:

  // Bounded ownership query; see the RenderManager ownership-lock contract above.
  virtual KODI::VIDEO::RendererColorCapabilities GetColorCapabilities() const
  {
    return {};
  }

  // Planning facts do not grant execution. Legacy backends use their ordinary capabilities.
  virtual KODI::VIDEO::RendererColorCapabilities GetPlanningColorCapabilities() const
  {
    return GetColorCapabilities();
  }

  // Bounded copied producer snapshot; see the ownership-lock contract above.
  virtual KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  GetOutputPreparationRenderTargetSnapshot() const
  {
    return {};
  }

  virtual KODI::VIDEO::VideoRenderTargetPreparationProducerSnapshot
  ObserveOutputPreparationRenderTarget(
      const std::optional<KODI::VIDEO::VideoPresentationWorkTicket>& /*ticket*/,
      const std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity>& /*field*/) const
  {
    return GetOutputPreparationRenderTargetSnapshot();
  }

  // Build an exact qualified render target without drawing it into the
  // physical presentation surface. This is the control-plane preparation
  // boundary used while video admission waits for native output activation.
  // Backends that do not own a qualified off-screen target keep the explicit
  // no-op default and therefore cannot fabricate target availability.
  virtual void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& /*handle*/) {}

  // Optional presentation-shape evidence for renderers that can prepare an
  // exact field-qualified off-screen target. Existing renderers retain the
  // original one-argument contract unchanged.
  virtual void PrepareQualifiedOutputRenderTarget(const RenderFrameHandle& handle,
                                                  uint32_t /*fieldFlags*/)
  {
    PrepareQualifiedOutputRenderTarget(handle);
  }

  // Value-only presentation-target realization seam. The default keeps
  // legacy renderers outside the modern target contract.
  virtual KODI::VIDEO::PresentationTargetRealizationParticipantObservation
  GetPresentationTargetRealizationObservation() const
  {
    return {};
  }
  // Exact B3 binding owned by this renderer instance. This is the source for
  // renderer-replacement handoff; common coordinator roles are only a
  // correlation check and must not be used to infer this binding.
  virtual std::optional<KODI::VIDEO::PresentationTargetRealizationBinding>
  GetPresentationTargetRealizationBinding() const
  {
    return std::nullopt;
  }
  // A renderer may retain multiple exact common generations across a physical
  // successor. Existing single-binding participants keep their original seam.
  virtual std::vector<KODI::VIDEO::PresentationTargetRealizationBinding>
  GetPresentationTargetRealizationBindings() const
  {
    const auto binding = GetPresentationTargetRealizationBinding();
    return binding ? std::vector<KODI::VIDEO::PresentationTargetRealizationBinding>{*binding}
                   : std::vector<KODI::VIDEO::PresentationTargetRealizationBinding>{};
  }
  virtual KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult
  RequestPresentationTargetRealizationRetirement(
      const KODI::VIDEO::PresentationTargetGeneration& /*targetGeneration*/,
      const KODI::VIDEO::PresentationTargetIdentity& /*targetIdentity*/)
  {
    return KODI::VIDEO::PresentationTargetRealizationRetirementRequestResult::NOT_PARTICIPATING;
  }
  // Explicit renderer-replacement handoff. A terminal result is published
  // only from the backend's positive native-resource quiescence boundary.
  virtual KODI::VIDEO::DisplacedPresentationTargetRealizationRetirementResult
  RetirePresentationTargetRealizationForReplacement(
      const KODI::VIDEO::PresentationTargetGeneration& /*targetGeneration*/,
      const KODI::VIDEO::PresentationTargetIdentity& /*targetIdentity*/)
  {
    return {};
  }
  virtual void BindPresentationTargetRealization(
      const KODI::VIDEO::PresentationTargetRealizationBinding& /*binding*/)
  {
  }
  virtual KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& /*output*/)
  {
    return KODI::VIDEO::ColorOutputSignalSubmissionStatus::UNSUPPORTED_COMPATIBILITY_PATH;
  }
  virtual KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignal(
      const KODI::VIDEO::VideoOutputColorState& output,
      const KODI::VIDEO::OutputImageDescriptionContract* /*imageDescription*/)
  {
    return SubmitColorOutputSignal(output);
  }
  virtual KODI::VIDEO::ColorOutputSignalSubmissionStatus SubmitColorOutputSignalForRuntimeRequest(
      const KODI::VIDEO::VideoOutputColorState& output,
      const KODI::VIDEO::OutputImageDescriptionContract* imageDescription,
      const KODI::WINDOWING::RuntimeOutputRequest* /*runtimeOutputRequest*/)
  {
    return SubmitColorOutputSignal(output, imageDescription);
  }

  // Bounded ownership query; see the RenderManager ownership-lock contract above.
  virtual bool IsPictureIdentityCurrent(
      int /*idx*/,
      const VideoPictureIdentity& /*identity*/) const
  {
    return false;
  }
  virtual bool IsPictureIdentityCurrent(
      const RenderFrameHandle& handle,
      const VideoPictureIdentity& identity) const
  {
    return IsPictureIdentityCurrent(handle.index, identity);
  }

  virtual void UnInit() = 0;
  virtual bool Flush(bool /*saveBuffers*/) { return false; }
  virtual RendererFlushResult FlushWithDisposition(const RenderFlushRequest& request)
  {
    return FlushWithDisposition(request.AllowsBufferReuse());
  }
  // Legacy backend adapter. A true result permits physical allocation reuse;
  // it never authorizes RenderManager to preserve logical presentation ownership.
  virtual RendererFlushResult FlushWithDisposition(bool saveBuffers)
  {
    RendererFlushResult result;
    result.buffersPreserved = Flush(saveBuffers);
    return result;
  }
  virtual void SetBufferSize(int numBuffers) { }
  virtual void ReleaseBuffer(int idx) { }
  virtual bool ReleaseBuffer(int idx, uint64_t /*generation*/)
  {
    ReleaseBuffer(idx);
    return true;
  }
  virtual bool ReleaseBuffer(const RenderFrameHandle& handle)
  {
    return ReleaseBuffer(handle.index, handle.generation);
  }
  // Compatibility completion query for renderers not yet migrated to
  // generation-qualified terminal release.
  virtual bool NeedBuffer(int idx) { return false; }

  virtual bool HasBufferOwnership(int idx) { return false; }
  virtual bool HasBufferOwnership(int idx, uint64_t /*generation*/)
  {
    return HasBufferOwnership(idx);
  }
  virtual bool HasBufferOwnership(const RenderFrameHandle& handle)
  {
    return HasBufferOwnership(handle.index, handle.generation);
  }
  // Logical retirement notification for an exact frame lifetime. This must
  // never be interpreted as physical completion or permission to reuse the
  // underlying backend resource.
  //
  // Compatibility renderers have no renderer-local logical-retirement state,
  // so the default implementation explicitly acknowledges the notification.
  // Strict renderers must override this and acknowledge only the exact
  // generation they actually retired (or had already retired).
  virtual RendererRetirementNotificationStatus RetireFrame(
      const RenderFrameHandle& /*handle*/,
      RendererRetirementReason /*reason*/)
  {
    return RendererRetirementNotificationStatus::ACCEPTED;
  }

  // Legacy compatibility adaptor for renderers that have not yet migrated to
  // an exact typed physical-completion implementation. NeedBuffer() and
  // HasBufferOwnership() cannot distinguish every strict release outcome, so
  // new renderers must override this method directly when synchronization,
  // importer, presenter, or other physical completion evidence is required.
  //
  // In particular, a standalone libplacebo renderer must implement the strict
  // exact-handle release contract directly rather than relying on these
  // compatibility booleans.
  virtual RendererReleaseStatus TryReleaseBuffer(
      const RenderFrameHandle& handle)
  {
    if (NeedBuffer(handle.index) ||
        HasBufferOwnership(handle))
    {
      return RendererReleaseStatus::PENDING;
    }

    return ReleaseBuffer(handle)
               ? RendererReleaseStatus::RELEASED
               : RendererReleaseStatus::BACKEND_ERROR;
  }
  // Diagnostic observation only. This must never retire, release, poll, or
  // otherwise mutate renderer/backend ownership.
  virtual RendererPhysicalOwnershipCensus GetPhysicalOwnershipCensus() const
  {
    return {};
  }

  // Terminal dependency handoff performed while the renderer object still
  // exists. Compatibility renderers do not expose an external physical owner,
  // so the default is deliberately fail-closed.
  virtual RendererTerminalPhysicalOwnershipTransferStatus TransferTerminalPhysicalOwnership()
  {
    return RendererTerminalPhysicalOwnershipTransferStatus::UNSUPPORTED;
  }

  virtual bool IsGuiLayer() { return true; }
  //! True when video never reaches the framebuffer: a DRM plane, an Android
  //! SurfaceView, the Amlogic video layer. Such a renderer must produce its
  //! own capture frame; every other renderer is served by reading the framebuffer.
  virtual bool VideoBypassesFramebuffer() { return !IsGuiLayer(); }
  //! True when video is composed separately from the GUI framebuffer, so the GUI need not be
  //! redrawn for every video frame: a hardware video plane, or a backend that composes video
  //! with a retained GUI target. Published as the player's video-layer state, which lets the
  //! GUI skip clean frames. Capture is decided by VideoBypassesFramebuffer(), not by this.
  virtual bool HasVideoPlane() { return VideoBypassesFramebuffer(); }
  //! True when steady-state video execution does not require the player GUI pass.
  //! This is not GUI resource reuse authority or framebuffer capture policy.
  [[nodiscard]] virtual bool SupportsIndependentPlayerGuiReuse() const
  {
    return false;
  }
  //! \brief Render this renderer's video frame for screencap into result.
  //! Overridden by renderers whose VideoBypassesFramebuffer() is true.
  //! Default: capture unavailable.
  virtual bool CaptureVideoFrame(const KODI::RENDERING::CAPTURE::CaptureSpec& spec,
                                 KODI::RENDERING::CAPTURE::CaptureResult& result)
  {
    return false;
  }
  // Render info, can be called before configure
  virtual CRenderInfo GetRenderInfo() { return CRenderInfo(); }
  virtual void Update() = 0;
  virtual void RenderUpdate(int index, int index2, bool clear, unsigned int flags, unsigned int alpha) = 0;
  virtual void RenderUpdate(const RenderFrameHandle& handle,
                            const RenderFrameHandle& handle2,
                            bool clear,
                            unsigned int flags,
                            unsigned int alpha);
  // RenderManager invokes this overload for an exact current presentation.
  // Existing renderers retain the legacy behaviour through the default shim.
  virtual RendererFrameRealizationResult RenderUpdate(
      const RenderFrameHandle& handle,
      const RenderFrameHandle& handle2,
      bool clear,
      unsigned int flags,
      unsigned int alpha,
      const RendererPresentationAuthorization& /*authorization*/,
      const IRendererPresentationAuthorizationValidator& /*validator*/)
  {
    RenderUpdate(handle, handle2, clear, flags, alpha);
    return {};
  }
  virtual bool RenderCapture(int index, CRenderCapture* capture) = 0;
  virtual bool RenderCapture(const RenderFrameHandle& handle,
                             CRenderCapture* capture);
  virtual CRenderCapture* GetRenderCapture() { return nullptr; }
  virtual bool ConfigChanged(const VideoPicture &picture) = 0;

  // Feature support
  virtual bool SupportsMultiPassRendering() = 0;
  virtual bool Supports(ERENDERFEATURE feature) const { return false; }
  virtual bool Supports(ESCALINGMETHOD method) const = 0;
  using RenderMethodChangedCallback = std::function<void(int)>;

  void SetRenderMethodChangedCallback(RenderMethodChangedCallback callback)
  {
    m_renderMethodChangedCallback = std::move(callback);
  }
  // Bounded ownership query; see the RenderManager ownership-lock contract above.
  virtual bool WantsDoublePass() { return false; }
  void SetFps(float fps) { m_fps = fps; }
  void SetViewMode(int viewMode);

  /*! \brief Get video rectangle and view window
  \param source is original size of the video
  \param dest is the target rendering area honoring aspect ratio of source
  \param view is the entire target rendering area for the video (including black bars)
  */
  void GetVideoRect(CRect& source, CRect& dest, CRect& view) const;
  [[nodiscard]] std::optional<KODI::VIDEO::VideoSemanticGeometryFacts> GetSemanticGeometryFacts()
      const;
  void SetSemanticGeometryChangedCallback(
      std::function<void(std::optional<KODI::VIDEO::VideoSemanticGeometryFacts>)> callback)
  {
    m_semanticGeometryChangedCallback = std::move(callback);
  }
  float GetAspectRatio() const;
  unsigned int GetOrientation() const { return m_renderOrientation; }

  static void SettingOptionsRenderMethodsFiller(const std::shared_ptr<const CSetting>& setting,
                                                std::vector<IntegerSettingOption>& list,
                                                int& current);

  void SetVideoSettings(const CVideoSettings& settings);
  //! Refresh semantic geometry inputs without forcing backend resource reconfiguration.
  void RefreshPresentationGeometry(const VideoPicture& picture, unsigned int orientation);

  // Gets debug info from render buffer
  virtual DEBUG_INFO_VIDEO GetDebugInfo(int idx) { return {}; }
  virtual DEBUG_INFO_VIDEO GetDebugInfo(const RenderFrameHandle& handle);

protected:
  void CalcDestRect(float offsetX,
                    float offsetY,
                    float width,
                    float height,
                    float inputFrameRatio,
                    float zoomAmount,
                    float verticalShift,
                    CRect& destRect);
  void CalcNormalRenderRect(float offsetX, float offsetY, float width, float height,
                            float inputFrameRatio, float zoomAmount, float verticalShift);
  void CalculateFrameAspectRatio(unsigned int desired_width, unsigned int desired_height);
  virtual void ManageRenderArea();
  virtual void ReorderDrawPoints();
  virtual EShaderFormat GetShaderFormat();
  void MarkDirty();
  void EnableAlwaysClip();

  //@todo drop those
  void saveRotatedCoords();//saves the current state of m_rotatedDestCoords
  void syncDestRectToRotatedPoints();//sync any changes of m_destRect to m_rotatedDestCoords
  void restoreRotatedCoords();//restore the current state of m_rotatedDestCoords from saveRotatedCoords

  unsigned int m_sourceWidth = 720;
  unsigned int m_sourceHeight = 480;
  float m_sourceFrameRatio = 1.0f;
  float m_fps = 0.0f;

  unsigned int m_renderOrientation = 0; // orientation of the video in degrees counter clockwise
  // for drawing the texture with glVertex4f (holds all 4 corner points of the destination rect
  // with correct orientation based on m_renderOrientation
  // 0 - top left, 1 - top right, 2 - bottom right, 3 - bottom left
  CPoint m_rotatedDestCoords[4];
  CPoint m_savedRotatedDestCoords[4]; //saved points from saveRotatedCoords call

  CRect m_destRect;
  CRect m_sourceRect;
  CRect m_viewRect;
  std::function<void(std::optional<KODI::VIDEO::VideoSemanticGeometryFacts>)>
      m_semanticGeometryChangedCallback;

  // rendering flags
  unsigned m_iFlags = 0;
  AVPixelFormat m_format = AV_PIX_FMT_NONE;

  void ReportRenderMethodChanged(int method)
  {
    if (m_renderMethodChangedCallback)
      m_renderMethodChangedCallback(method);
  }

  RenderMethodChangedCallback m_renderMethodChangedCallback;

  CVideoSettings m_videoSettings;

private:
  bool m_alwaysClip = false;
};
