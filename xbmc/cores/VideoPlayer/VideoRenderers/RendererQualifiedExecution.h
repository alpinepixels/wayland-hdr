/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/LayeredVideoContribution.h"
#include "cores/VideoPlayer/DVDCodecs/Video/SourceContributorIdentity.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"
#include "cores/VideoPlayer/VideoColorRenderExecution.h"
#include "cores/VideoPlayer/PresentationTargetIdentity.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <variant>

namespace KODI::VIDEO
{

// The qualified-execution role is deliberately separate from policy
// capabilities and submission ownership. A registered renderer must state
// whether it is the exact executor for immutable qualified requests, is
// direct-only, or has an explicitly isolated legacy bridge.
enum class RendererQualifiedExecutionClass
{
  MODERN_QUALIFIED_EXECUTOR,
  DIRECT_ONLY,
  EXPLICIT_LEGACY_COMPATIBILITY,
};

// Describes a renderer's structural ability to execute qualified requests.
// This is deliberately separate from RendererColorCapabilities (policy input),
// buffer ownership and presentation authority.
struct RendererQualifiedExecutionCapability
{
  uint64_t rendererGeneration{0};
  bool exactExecution{false};
  bool authorizedSafeFallback{false};
};

/*!
 * \brief Immutable source-contributor facts consumed by one qualified execution.
 *
 * The optional enhancement form is intentionally limited to the current
 * packed-source proof: it must name the same exact compressed contributor as
 * the primary. Independent container tracks are not represented here until a
 * per-frame container association boundary exists; PTS/DTS are diagnostics,
 * never association authority.
 */
struct EnhancedVideoContributorExecutionFacts
{
  SourceContributorIdentity identity;
  uint32_t decoderEpoch{};
  double pts{};
  double dts{};
  std::optional<VideoSourceColorState> colorState;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return identity.IsValid() && (!colorState || colorState->IsStructurallyValid());
  }
};

struct QualifiedVideoExecutionContributors
{
  SourceContributorIdentity primary;
  std::optional<EnhancedVideoContributorExecutionFacts> enhancement;
  std::optional<LayeredContributionAssociation> association;
  std::optional<VideoPresentationWorkTicket> presentationWorkTicket{};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    // Primary-only compatibility remains valid for codecs/builds which do not
    // yet publish source provenance. An association may arrive before its
    // decoded enhancement; it remains immutable provenance only and cannot
    // authorize an enhancement execution. Without an external association,
    // the sole supported enhancement proof remains packed dovi_split.
    if (association &&
        ValidateLayeredContributionAssociation(association, primary, primary.timelineGeneration) !=
            LayeredContributionAssociationValidation::ACCEPTED)
    {
      return false;
    }
    if (!enhancement)
      return !association || primary.IsValid();
    if (!primary.IsValid() || !enhancement->IsStructurallyValid())
      return false;
    if (association)
      return enhancement->identity == association->enhancement;
    return enhancement->identity == primary;
  }
};

enum class QualifiedVideoResourceRequirement
{
  NONE,
  OPTIONAL,
  REQUIRED,
};

/*!
 * \brief Backend-neutral facts for one source resource
 * participating in a qualified presentation.
 *
 * sourceLayoutKind is decoded/source truth.
 *
 * requirement is frozen execution-policy truth. OPTIONAL is
 * represented explicitly, but no current producer may infer
 * OPTIONAL merely because PRIMARY remains available.
 */
struct QualifiedVideoResourceFacts
{
  VideoSourceLayoutKind sourceLayoutKind{
      VideoSourceLayoutKind::UNKNOWN};

  QualifiedVideoResourceRequirement requirement{
      QualifiedVideoResourceRequirement::NONE};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    switch (requirement)
    {
      case QualifiedVideoResourceRequirement::NONE:
      case QualifiedVideoResourceRequirement::OPTIONAL:
      case QualifiedVideoResourceRequirement::REQUIRED:
        return true;
    }

    return false;
  }
};

/*!
 * \brief Frozen PRIMARY / AUXILIARY qualification facts.
 *
 * PRIMARY is always required for a real video presentation.
 *
 * AUXILIARY is independently NONE, OPTIONAL or REQUIRED.
 * Requirement does not grant ownership and does not change
 * contributor association semantics.
 */
struct QualifiedVideoResourceSet
{
  QualifiedVideoResourceFacts primary{
      VideoSourceLayoutKind::UNKNOWN,
      QualifiedVideoResourceRequirement::REQUIRED};

  QualifiedVideoResourceFacts auxiliary{
      VideoSourceLayoutKind::UNKNOWN,
      QualifiedVideoResourceRequirement::NONE};

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return primary.IsStructurallyValid() &&
           auxiliary.IsStructurallyValid() &&
           primary.requirement ==
               QualifiedVideoResourceRequirement::REQUIRED;
  }

  // Contributor requirements follow the already-authorized operation, not a
  // source-format label. The source residual fact distinguishes FEL from MEL;
  // policy disposition and operation fields prove that reconstruction was
  // actually selected. Physical contributor availability is checked later.
  [[nodiscard]] static QualifiedVideoResourceSet ForAuthorizedProcessing(
      const VideoSourceColorState& source,
      const VideoProcessingColorState& processing,
      PolicyDisposition disposition,
      ColorExecutionDisposition execution,
      SafeFallbackExecution fallback,
      VideoSourceLayoutKind auxiliaryLayout = VideoSourceLayoutKind::UNKNOWN) noexcept
  {
    const bool mandatoryResidualReconstruction =
        source.dolbyVision &&
        source.dolbyVision->residualRequirement == DolbyVisionResidualRequirement::REQUIRED &&
        disposition == PolicyDisposition::SUPPORTED &&
        execution == ColorExecutionDisposition::QUALIFIED &&
        fallback == SafeFallbackExecution::NONE &&
        processing.path == ProcessingPath::COLOR_PROCESSOR &&
        processing.dolbyVisionReshape == DolbyVisionReshapeMode::REQUIRED &&
        processing.dynamicMetadata == DynamicMetadataMode::PROCESS;

    return {{source.layout.kind, QualifiedVideoResourceRequirement::REQUIRED},
            {auxiliaryLayout,
             mandatoryResidualReconstruction ? QualifiedVideoResourceRequirement::REQUIRED
                                            : QualifiedVideoResourceRequirement::NONE}};
  }

  [[nodiscard]] bool MatchesAuthorizedProcessing(
      const VideoSourceColorState& source,
      const VideoProcessingColorState& processing,
      PolicyDisposition disposition,
      ColorExecutionDisposition execution,
      SafeFallbackExecution fallback) const noexcept
  {
    const auto expected = ForAuthorizedProcessing(source, processing, disposition, execution,
                                                  fallback, auxiliary.sourceLayoutKind);
    return IsStructurallyValid() && primary.sourceLayoutKind == source.layout.kind &&
           auxiliary.requirement == expected.auxiliary.requirement;
  }
};


/*!\brief S08-authorized execution transport for one exact presentation.
 *
 * DIRECT deliberately has its own immutable representation for execution
 * authorization.  It still carries the exact processing policy selected
 * upstream so downstream policy observers do not have to reconstruct it.
 * BuildDirect() intentionally ignores that policy for native execution:
 * S08 has proved that the direct source/output relationship needs no
 * color-processor operation. PROCESS retains the existing request unchanged.
 */
struct DirectVideoExecutionAuthorization
{
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  VideoSourceColorState source;
  VideoProcessingColorState processing;
  VideoOutputColorState desiredOutput;
  PolicyDisposition disposition{PolicyDisposition::INVALID_INPUT};
  ColorExecutionDisposition execution{ColorExecutionDisposition::REJECT};
  SafeFallbackExecution safeFallbackExecution{SafeFallbackExecution::NONE};
  PolicyReason reason{PolicyReason::INVALID_SOURCE};
  uint64_t rendererGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t displayGeneration{};
  uint64_t settingsGeneration{};
  SourceScanMode scanMode{SourceScanMode::PROGRESSIVE};
  VideoVisibleCrop visibleCrop;
  std::optional<float> displayPeakLuminanceNits;
  std::optional<OutputEnvironmentSnapshot> outputEnvironment;
  VideoFieldProcessingRequirement fieldRequirement;

  [[nodiscard]] VideoColorRenderRequest ToRenderRequest() const
  {
    VideoColorRenderRequest request;
    request.identity = identity;
    request.handle = handle;
    request.source = source;
    request.processing = processing;
    request.desiredOutput = desiredOutput;
    request.disposition = disposition;
    request.execution = execution;
    request.safeFallbackExecution = safeFallbackExecution;
    request.reason = reason;
    request.rendererGeneration = rendererGeneration;
    request.rendererExecutionGeneration = rendererExecutionGeneration;
    request.displayGeneration = displayGeneration;
    request.settingsGeneration = settingsGeneration;
    request.scanMode = scanMode;
    request.visibleCrop = visibleCrop;
    request.displayPeakLuminanceNits = displayPeakLuminanceNits;
    request.outputEnvironment = outputEnvironment;
    request.fieldRequirement = fieldRequirement;
    return request;
  }

  [[nodiscard]] bool IsGenerationQualified() const noexcept
  {
    return identity.IsValid() && handle.index >= 0 && handle.HasGeneration() &&
           source.IsStructurallyValid() && IsVideoColorOutputStateValid(desiredOutput) &&
           ((disposition == PolicyDisposition::SUPPORTED &&
             execution == ColorExecutionDisposition::DIRECT &&
             safeFallbackExecution == SafeFallbackExecution::NONE) ||
            (disposition == PolicyDisposition::SAFE_FALLBACK &&
             execution == ColorExecutionDisposition::SAFE_FALLBACK &&
             safeFallbackExecution == SafeFallbackExecution::DIRECT_PRESENTATION)) &&
           rendererGeneration != 0 &&
           rendererExecutionGeneration != 0 && displayGeneration != 0 && settingsGeneration != 0 &&
           fieldRequirement.IsStructurallyValidFor(identity, scanMode);
  }
};

enum class QualifiedVideoExecutionKind
{
  DIRECT,
  PROCESS,
};

struct QualifiedVideoExecution
{
  QualifiedVideoExecutionKind kind{QualifiedVideoExecutionKind::DIRECT};
  std::variant<DirectVideoExecutionAuthorization, VideoColorRenderRequest> value;
  QualifiedVideoExecutionContributors contributors;
  QualifiedVideoResourceSet resources;

  [[nodiscard]] static QualifiedVideoExecution Direct(DirectVideoExecutionAuthorization direct,
      QualifiedVideoExecutionContributors contributors = {},
      std::optional<QualifiedVideoResourceSet> resources = std::nullopt)
  {
    auto resolvedResources = resources.value_or(QualifiedVideoResourceSet{
        {direct.source.layout.kind, QualifiedVideoResourceRequirement::REQUIRED},
        {VideoSourceLayoutKind::UNKNOWN, QualifiedVideoResourceRequirement::NONE}});
    return {QualifiedVideoExecutionKind::DIRECT, std::move(direct), std::move(contributors),
            std::move(resolvedResources)};
  }
  [[nodiscard]] static QualifiedVideoExecution Process(
      VideoColorRenderRequest request,
      QualifiedVideoExecutionContributors contributors = {},
      std::optional<QualifiedVideoResourceSet> resources = std::nullopt)
  {
    const auto auxiliaryLayout =
        contributors.enhancement && contributors.enhancement->colorState
            ? contributors.enhancement->colorState->layout.kind
            : VideoSourceLayoutKind::UNKNOWN;
    auto resolvedResources = resources.value_or(QualifiedVideoResourceSet::ForAuthorizedProcessing(
        request.source, request.processing, request.disposition, request.execution,
        request.safeFallbackExecution, auxiliaryLayout));
    return {QualifiedVideoExecutionKind::PROCESS, std::move(request), std::move(contributors),
            std::move(resolvedResources)};
  }
  [[nodiscard]] const DirectVideoExecutionAuthorization* DirectAuthorization() const noexcept
  {
    return kind == QualifiedVideoExecutionKind::DIRECT
               ? std::get_if<DirectVideoExecutionAuthorization>(&value)
               : nullptr;
  }
  [[nodiscard]] const VideoColorRenderRequest* ProcessRequest() const noexcept
  {
    return kind == QualifiedVideoExecutionKind::PROCESS
               ? std::get_if<VideoColorRenderRequest>(&value)
               : nullptr;
  }
  [[nodiscard]] bool IsGenerationQualified() const noexcept
  {
    if (!contributors.IsStructurallyValid() || !resources.IsStructurallyValid())
      return false;
    if (const auto* direct = DirectAuthorization())
      return direct->IsGenerationQualified() &&
             resources.primary.sourceLayoutKind == direct->source.layout.kind &&
             resources.auxiliary.requirement == QualifiedVideoResourceRequirement::NONE &&
             (!contributors.presentationWorkTicket ||
              (contributors.presentationWorkTicket->IsValid() &&
               contributors.presentationWorkTicket->source == direct->identity &&
               contributors.presentationWorkTicket->handle == direct->handle &&
               contributors.presentationWorkTicket->rendererExecutionGeneration ==
                   direct->rendererExecutionGeneration));
    if (const auto* process = ProcessRequest())
      return process->IsGenerationQualified() &&
             resources.MatchesAuthorizedProcessing(
                 process->source, process->processing, process->disposition,
                 process->execution, process->safeFallbackExecution) &&
             (resources.auxiliary.requirement != QualifiedVideoResourceRequirement::REQUIRED ||
              (contributors.enhancement && contributors.enhancement->decoderEpoch != 0 &&
               (!contributors.enhancement->colorState ||
                resources.auxiliary.sourceLayoutKind ==
                    contributors.enhancement->colorState->layout.kind))) &&
             (!contributors.presentationWorkTicket ||
              (contributors.presentationWorkTicket->IsValid() &&
               contributors.presentationWorkTicket->source == process->identity &&
               contributors.presentationWorkTicket->handle == process->handle &&
               contributors.presentationWorkTicket->rendererExecutionGeneration ==
                   process->rendererExecutionGeneration));
    return false;
  }
  [[nodiscard]] const VideoPictureIdentity* Identity() const noexcept
  {
    if (const auto* direct = DirectAuthorization())
      return &direct->identity;
    if (const auto* process = ProcessRequest())
      return &process->identity;
    return nullptr;
  }
  [[nodiscard]] const RenderFrameHandle* Handle() const noexcept
  {
    if (const auto* direct = DirectAuthorization())
      return &direct->handle;
    if (const auto* process = ProcessRequest())
      return &process->handle;
    return nullptr;
  }
  [[nodiscard]] uint64_t RendererExecutionGeneration() const noexcept
  {
    if (const auto* direct = DirectAuthorization())
      return direct->rendererExecutionGeneration;
    if (const auto* process = ProcessRequest())
      return process->rendererExecutionGeneration;
    return 0;
  }
};

enum class RendererQualifiedExecutionDisposition
{
  EXACT_EXECUTION,
  AUTHORIZED_SAFE_FALLBACK,
  REJECTED,
};

enum class RendererQualifiedExecutionRejection
{
  NONE,
  INVALID_REQUEST,
  STALE_RENDERER_GENERATION,
  UNSUPPORTED_PROCESSING,
  FALLBACK_NOT_AUTHORIZED,
  EXECUTION_TARGET_UNAVAILABLE,
  OUTPUT_ENVIRONMENT_IDENTITY_MISMATCH,
  // The exact runtime/graph is valid, but another synchronous CPU graph
  // transaction currently owns its mutable operation state. This is retryable
  // before RenderManager issues any work ticket.
  GRAPH_OPERATION_BUSY,
};

//! Optional backend-owned lifetime context for one accepted renderer admission. It is move-only
//! through RendererQualifiedExecutionAdmission and has no ticket, producer, or presentation side
//! effects when destroyed.
class RendererQualifiedExecutionAdmissionContext
{
public:
  virtual ~RendererQualifiedExecutionAdmissionContext() = default;
  [[nodiscard]] virtual const void* BackendTypeTag() const noexcept = 0;
};

// Exact backend route observed while admitting one immutable video request. This is execution
// provenance only: it grants neither output-transition nor physical-presentation authority.
struct RendererOutputExecutionBinding
{
  OutputOwnerInstanceIdentity owner;
  uint64_t runtimeGeneration{0};
  OutputPolicyGenerationIdentity outputPolicy;
  OutputEnvironmentIdentity outputEnvironment;
  uint64_t executionContextGeneration{0};
  PresentationTargetGeneration presentationGeneration;
  PresentationTargetIdentity presentationIdentity;
  // Semantic PQ metadata resource only. Native linear SDR owns its physical description
  // separately in the exact candidate scope's NativeLinearSdrWitness.
  uint64_t imageDescriptionResourceGeneration{0};

  void BindSemanticImageDescriptionResource(uint64_t physicalResourceGeneration) noexcept
  {
    imageDescriptionResourceGeneration =
        presentationIdentity.output.surfaceEncoding == OutputSurfaceEncoding::PQ
            ? physicalResourceGeneration
            : 0;
  }

  [[nodiscard]] bool IsValid() const noexcept
  {
    return owner.IsValid() && runtimeGeneration != 0 && outputPolicy.IsValid() &&
           outputEnvironment.IsValid() && executionContextGeneration != 0 &&
           presentationGeneration.IsValid() && presentationIdentity.IsValid();
  }
  friend bool operator==(const RendererOutputExecutionBinding&,
                         const RendererOutputExecutionBinding&) = default;
};

//! Exact active-runtime operands for a rejected environment comparison. This is observation only
//! and cannot authorize execution or presentation.
struct RendererOutputEnvironmentMismatchObservation
{
  OutputOwnerInstanceIdentity runtimeOwner;
  uint64_t runtimeGeneration{};
  OutputPolicyGenerationIdentity outputPolicy;
  OutputEnvironmentIdentity runtimeEnvironment;
  PresentationTargetGeneration presentationGeneration;
  PresentationTargetIdentity presentationIdentity;
};

// Renderer admission evidence for one immutable request. It intentionally
// carries neither backend/caller resource ownership nor presentation rights.
struct RendererQualifiedExecutionAdmission
{
  RendererQualifiedExecutionDisposition disposition{
      RendererQualifiedExecutionDisposition::REJECTED};
  RendererQualifiedExecutionRejection rejection{
      RendererQualifiedExecutionRejection::INVALID_REQUEST};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  uint64_t rendererGeneration{0};
  uint64_t rendererExecutionGeneration{0};
  std::optional<RendererOutputExecutionBinding> outputBinding;
  std::optional<RendererOutputEnvironmentMismatchObservation> outputEnvironmentMismatch;
  std::unique_ptr<RendererQualifiedExecutionAdmissionContext> backendContext;

  RendererQualifiedExecutionAdmission() = default;
  RendererQualifiedExecutionAdmission(const RendererQualifiedExecutionAdmission&) = delete;
  RendererQualifiedExecutionAdmission& operator=(
      const RendererQualifiedExecutionAdmission&) = delete;
  RendererQualifiedExecutionAdmission(RendererQualifiedExecutionAdmission&&) noexcept = default;
  RendererQualifiedExecutionAdmission& operator=(
      RendererQualifiedExecutionAdmission&&) noexcept = default;
  RendererQualifiedExecutionAdmission(
      RendererQualifiedExecutionDisposition acceptedDisposition,
      RendererQualifiedExecutionRejection rejectedReason,
      VideoPictureIdentity sourceIdentity,
      RenderFrameHandle sourceHandle,
      uint64_t policyGeneration,
      uint64_t executionGeneration,
      std::optional<RendererOutputExecutionBinding> outputExecutionBinding = std::nullopt,
      std::optional<RendererOutputEnvironmentMismatchObservation> environmentMismatch =
          std::nullopt,
      std::unique_ptr<RendererQualifiedExecutionAdmissionContext> lifetimeContext = {})
    : disposition(acceptedDisposition),
      rejection(rejectedReason),
      identity(sourceIdentity),
      handle(sourceHandle),
      rendererGeneration(policyGeneration),
      rendererExecutionGeneration(executionGeneration),
      outputBinding(std::move(outputExecutionBinding)),
      outputEnvironmentMismatch(std::move(environmentMismatch)),
      backendContext(std::move(lifetimeContext))
  {
  }

  [[nodiscard]] bool IsAccepted() const noexcept
  {
    return disposition != RendererQualifiedExecutionDisposition::REJECTED &&
           rejection == RendererQualifiedExecutionRejection::NONE;
  }
};

[[nodiscard]] inline RendererQualifiedExecutionAdmission RejectQualifiedVideoExecution(
    const QualifiedVideoExecution& execution,
    RendererQualifiedExecutionRejection rejection) noexcept
{
  const auto* identity = execution.Identity();
  const auto* handle = execution.Handle();
  const uint64_t rendererGeneration = execution.DirectAuthorization()
                                          ? execution.DirectAuthorization()->rendererGeneration
                                          : execution.ProcessRequest()
                                                ? execution.ProcessRequest()->rendererGeneration
                                                : 0;
  return {RendererQualifiedExecutionDisposition::REJECTED, rejection, identity ? *identity : VideoPictureIdentity{},
          handle ? *handle : RenderFrameHandle{}, rendererGeneration,
          execution.RendererExecutionGeneration(), std::nullopt, std::nullopt};
}

[[nodiscard]] inline RendererQualifiedExecutionAdmission AdmitDirectVideoExecution(
    const QualifiedVideoExecution& execution) noexcept
{
  const auto* direct = execution.DirectAuthorization();
  if (direct == nullptr || !direct->IsGenerationQualified())
    return RejectQualifiedVideoExecution(execution,
                                         RendererQualifiedExecutionRejection::INVALID_REQUEST);
  return {RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
          RendererQualifiedExecutionRejection::NONE, direct->identity, direct->handle,
          direct->rendererGeneration, direct->rendererExecutionGeneration, std::nullopt,
          std::nullopt};
}

[[nodiscard]] inline bool IsRendererQualifiedFallbackAuthorized(
    const VideoColorRenderRequest& request) noexcept
{
  return request.execution == ColorExecutionDisposition::SAFE_FALLBACK &&
         request.safeFallbackExecution != SafeFallbackExecution::NONE;
}

[[nodiscard]] inline RendererQualifiedExecutionAdmission RejectRendererQualifiedExecution(
    const VideoColorRenderRequest& request,
    RendererQualifiedExecutionRejection rejection) noexcept
{
  return {RendererQualifiedExecutionDisposition::REJECTED, rejection, request.identity,
          request.handle, request.rendererGeneration, request.rendererExecutionGeneration,
          std::nullopt, std::nullopt};
}

[[nodiscard]] inline RendererQualifiedExecutionAdmission AdmitRendererQualifiedExecution(
    const VideoColorRenderRequest& request,
    const RendererQualifiedExecutionCapability& capability) noexcept
{
  if (!request.IsGenerationQualified())
    return RejectRendererQualifiedExecution(request,
                                            RendererQualifiedExecutionRejection::INVALID_REQUEST);
  if (capability.rendererGeneration == 0 ||
      capability.rendererGeneration != request.rendererGeneration)
  {
    return RejectRendererQualifiedExecution(
        request, RendererQualifiedExecutionRejection::STALE_RENDERER_GENERATION);
  }

  if (request.execution == ColorExecutionDisposition::QUALIFIED && capability.exactExecution)
  {
    return {RendererQualifiedExecutionDisposition::EXACT_EXECUTION,
            RendererQualifiedExecutionRejection::NONE, request.identity, request.handle,
            request.rendererGeneration, request.rendererExecutionGeneration, std::nullopt,
            std::nullopt};
  }

  if (IsRendererQualifiedFallbackAuthorized(request) && capability.authorizedSafeFallback)
  {
    return {RendererQualifiedExecutionDisposition::AUTHORIZED_SAFE_FALLBACK,
            RendererQualifiedExecutionRejection::NONE, request.identity, request.handle,
            request.rendererGeneration, request.rendererExecutionGeneration, std::nullopt,
            std::nullopt};
  }

  return RejectRendererQualifiedExecution(
      request, request.execution == ColorExecutionDisposition::SAFE_FALLBACK
                   ? RendererQualifiedExecutionRejection::FALLBACK_NOT_AUTHORIZED
                   : RendererQualifiedExecutionRejection::UNSUPPORTED_PROCESSING);
}

} // namespace KODI::VIDEO
