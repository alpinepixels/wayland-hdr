/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoOutputCoordinator.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <limits>
#include <string_view>
#include <type_traits>

#include "utils/log.h"
#include "utils/FlightRecorder.h"

namespace KODI::VIDEO
{
namespace
{
struct CoordinatorStateSnapshot
{
  uint64_t activeOwner{};
  uint64_t activeTransition{};
  uint64_t activeCorrelationLifetime{};
  uint64_t activeCorrelationTransition{};
  uint64_t pendingTransition{};
  int pendingState{-1};
  uint64_t activeOutputGeneration{};
  uint64_t activeTargetGeneration{};
  uint64_t activeSurfaceGeneration{};
  uint64_t activeDrawable{};
  uint64_t activeRequestGeneration{};
  uint64_t activeRequestSemantics{};
  uint64_t pendingRequestGeneration{};
  uint64_t pendingRequestSemantics{};
  uint64_t activeMetadataSemantics{};
  uint64_t activeSurfaceSemantics{};
};

uint64_t PackOutputRequest(const std::optional<KODI::WINDOWING::RuntimeOutputRequest>& request)
{
  return request ? (static_cast<uint64_t>(request->domain) << 32) |
                       static_cast<uint64_t>(request->participants)
                 : 0;
}

uint64_t PackMetadata(const OutputImageDescriptionContract& metadata)
{
  return (static_cast<uint64_t>(metadata.encoding) << 24) |
         (static_cast<uint64_t>(metadata.primaries) << 16) |
         (static_cast<uint64_t>(metadata.transfer) << 8) |
         static_cast<uint64_t>(metadata.range);
}

uint64_t PackSurface(const PhysicalOutputSurfaceContract& surface)
{
  return (static_cast<uint64_t>(surface.encoding) << 16) |
         (static_cast<uint64_t>(surface.channelDepth) << 8) |
         static_cast<uint64_t>(surface.range);
}

uint16_t CoordinatorOperationCode(std::string_view operation) noexcept
{
  constexpr std::string_view operations[]{
      "cancel-pending-for-replacement", "request-rebound-active", "request-pending",
      "adopt-existing-baseline", "mark-ready", "bind-runtime-output-target",
      "replace-cancelled-runtime-candidate", "discard-prepared-runtime-candidate",
      "begin-destructive-activation", "abort-destructive-activation", "record-previous-surface",
      "fail-pending", "fail-destructive-activation", "restore-active", "fail-restoration",
      "presented-gui-sdr-baseline-replacement"};
  for (std::size_t i = 0; i < std::size(operations); ++i)
  {
    if (operations[i] == operation)
      return static_cast<uint16_t>(i + 1);
  }
  return 0;
}

uint16_t CoordinatorResultCode(std::string_view result) noexcept
{
  constexpr std::string_view results[]{
      "CANCELLED", "CANCELLED_OLDER_PENDING", "REBOUND_ACTIVE", "REQUESTED",
      "ADOPTED_BASELINE", "READY", "DISCARDED", "ACTIVATING", "PRESERVED", "DESTROYED",
      "FAILED_PRESERVED_ACTIVE", "ACTIVATION_FAILED_INACTIVE", "RESTORED_ACTIVE",
      "RESTORATION_FAILED_INACTIVE"};
  for (std::size_t i = 0; i < std::size(results); ++i)
  {
    if (results[i] == result)
      return static_cast<uint16_t>(i + 1);
  }
  return 0;
}

CoordinatorStateSnapshot SnapshotState(const std::optional<ActiveOutputRecord>& active,
                                       const std::optional<PendingOutputRecord>& pending)
{
  CoordinatorStateSnapshot snapshot;
  if (active)
  {
    snapshot.activeOwner = active->ownerIdentity.value;
    snapshot.activeTransition = active->transitionGeneration;
    if (active->transitionProvenance)
      snapshot.activeCorrelationLifetime =
          active->transitionProvenance->coordinatorLifetimeIdentity.value;
    if (active->transitionProvenance)
      snapshot.activeCorrelationTransition =
          active->transitionProvenance->transitionGeneration;
    snapshot.activeOutputGeneration = active->outputGeneration;
    if (active->targetUse)
    {
      snapshot.activeTargetGeneration = active->targetUse->targetGeneration.value;
      snapshot.activeSurfaceGeneration = active->targetUse->targetIdentity.surface.generation;
      snapshot.activeDrawable = active->targetUse->targetIdentity.drawable.value;
    }
    if (active->authorization.runtimeOutputRequest)
    {
      snapshot.activeRequestGeneration = active->authorization.runtimeOutputRequest->generation;
      snapshot.activeRequestSemantics = PackOutputRequest(active->authorization.runtimeOutputRequest);
    }
    snapshot.activeMetadataSemantics = PackMetadata(active->contracts.metadata);
    snapshot.activeSurfaceSemantics = PackSurface(active->contracts.surface);
  }
  if (pending)
  {
    snapshot.pendingTransition = pending->transitionGeneration;
    snapshot.pendingState = static_cast<int>(pending->state);
    if (pending->authorization.runtimeOutputRequest)
    {
      snapshot.pendingRequestGeneration = pending->authorization.runtimeOutputRequest->generation;
      snapshot.pendingRequestSemantics = PackOutputRequest(pending->authorization.runtimeOutputRequest);
    }
  }
  return snapshot;
}

void LogStateMutation(const char* operation,
                      const std::optional<OutputTransitionCorrelation>& incoming,
                      const char* result, const CoordinatorStateSnapshot& before,
                      const CoordinatorStateSnapshot& after)
{
  const uint16_t resultCode = CoordinatorResultCode(result);
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VIDEO_OUTPUT_AUTHORITY,
      KODI::UTILS::FlightEvent::STATE, resultCode, CoordinatorOperationCode(operation),
      {incoming ? incoming->coordinatorLifetimeIdentity.value : 0,
       incoming ? incoming->transitionGeneration : 0,
       before.activeOwner, after.activeOwner, before.activeTransition,
       after.activeTransition, before.pendingTransition, after.pendingTransition,
       before.activeCorrelationLifetime, before.activeCorrelationTransition,
       after.activeCorrelationLifetime, after.activeCorrelationTransition});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VIDEO_OUTPUT_AUTHORITY,
      KODI::UTILS::FlightEvent::STATE, resultCode,
      static_cast<uint16_t>(100 + CoordinatorOperationCode(operation)),
      {before.activeOutputGeneration, after.activeOutputGeneration,
       before.activeTargetGeneration, after.activeTargetGeneration,
       before.activeSurfaceGeneration, after.activeSurfaceGeneration,
       before.activeDrawable, after.activeDrawable,
       static_cast<uint64_t>(before.pendingState + 1),
       static_cast<uint64_t>(after.pendingState + 1),
       before.pendingRequestGeneration, after.pendingRequestGeneration});
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::VIDEO_OUTPUT_AUTHORITY,
      KODI::UTILS::FlightEvent::STATE, resultCode,
      static_cast<uint16_t>(200 + CoordinatorOperationCode(operation)),
      {before.activeRequestGeneration, after.activeRequestGeneration,
       before.activeRequestSemantics, after.activeRequestSemantics,
       before.pendingRequestGeneration, after.pendingRequestGeneration,
       before.pendingRequestSemantics, after.pendingRequestSemantics,
       before.activeMetadataSemantics, after.activeMetadataSemantics,
       before.activeSurfaceSemantics, after.activeSurfaceSemantics});
  CLog::Log(LOGDEBUG,
            "OUTPUT-COORDINATOR-MUTATION operation={} incoming={}:{} result={} "
            "activeOwner={}->{} activeTransition={}->{} activeCorrelation={}:{}->{}:{} "
            "pending={}/{}->{} /{}",
            operation, incoming ? incoming->coordinatorLifetimeIdentity.value : 0,
            incoming ? incoming->transitionGeneration : 0, result, before.activeOwner,
            after.activeOwner, before.activeTransition, after.activeTransition,
            before.activeCorrelationLifetime, before.activeCorrelationTransition,
            after.activeCorrelationLifetime, after.activeCorrelationTransition,
            before.pendingTransition, before.pendingState, after.pendingTransition,
            after.pendingState);
}

std::optional<OutputCoordinatorLifetimeIdentity> AllocateCoordinatorLifetimeIdentity()
{
  static std::atomic<uint64_t> nextIdentity{0};
  uint64_t current = nextIdentity.load(std::memory_order_relaxed);
  while (current != std::numeric_limits<uint64_t>::max())
  {
    if (nextIdentity.compare_exchange_weak(current, current + 1, std::memory_order_relaxed))
      return OutputCoordinatorLifetimeIdentity{current + 1};
  }
  return std::nullopt;
}

bool SameOptionalFloat(const std::optional<float>& left, const std::optional<float>& right)
{
  return left.has_value() == right.has_value() && (!left || *left == *right);
}

bool ValidOptionalNonNegative(const std::optional<float>& value)
{
  return !value || (std::isfinite(*value) && *value >= 0.0F);
}

bool ValidContracts(const VideoOutputContracts& contracts)
{
  if (contracts.surface.channelDepth == 0 || contracts.outputWidth == 0 ||
      contracts.outputHeight == 0 || contracts.executionContextGeneration == 0 ||
      (contracts.participants == OutputParticipantComposition::GUI_ONLY &&
       contracts.videoRenderTargetRequired) ||
      (contracts.participants == OutputParticipantComposition::VIDEO_GUI &&
       !contracts.videoRenderTargetRequired) ||
      (contracts.videoRenderTargetRequired &&
       (contracts.target.width == 0 || contracts.target.height == 0 ||
        contracts.target.executionContextGeneration == 0 ||
        contracts.target.width != contracts.outputWidth ||
        contracts.target.height != contracts.outputHeight ||
        contracts.target.executionContextGeneration != contracts.executionContextGeneration)) ||
      !std::isfinite(contracts.gui.sdrReferenceWhiteNits) ||
      contracts.gui.sdrReferenceWhiteNits <= 0.0F ||
      (contracts.videoRenderTargetRequired &&
       (!ValidOptionalNonNegative(contracts.target.minimumLuminanceNits) ||
        !ValidOptionalNonNegative(contracts.target.peakLuminanceNits))) ||
      contracts.metadata.linearSdrReferenceWhiteNits || contracts.metadata.linearHdrBt2020 ||
      !contracts.metadata.staticMetadata.IsStructurallyValid())
    return false;

  const auto orderedLuminance =
      [](const std::optional<float>& minimum, const std::optional<float>& peak)
  { return !minimum || !peak || *minimum <= *peak; };
  if ((contracts.videoRenderTargetRequired &&
       !orderedLuminance(contracts.target.minimumLuminanceNits,
                         contracts.target.peakLuminanceNits)) ||
      contracts.surface.range != contracts.metadata.range ||
      (contracts.videoRenderTargetRequired &&
       contracts.surface.range != contracts.target.range) ||
      contracts.surface.range != contracts.gui.range)
    return false;

  const auto expectedTransfer = [](OutputSurfaceEncoding encoding)
  {
    switch (encoding)
    {
      case OutputSurfaceEncoding::SDR:
        return OutputColorTransfer::SDR;
      case OutputSurfaceEncoding::PQ:
        return OutputColorTransfer::PQ;
      case OutputSurfaceEncoding::HLG:
        return OutputColorTransfer::HLG;
    }
    return OutputColorTransfer::SDR;
  };
  const auto targetMatches = [&contracts]()
  {
    switch (contracts.surface.encoding)
    {
      case OutputSurfaceEncoding::SDR:
        return contracts.metadata.primaries == OutputColorPrimaries::BT709 &&
               (!contracts.videoRenderTargetRequired ||
                (contracts.target.encoding == OutputEncoding::SDR_BT709 &&
                 contracts.target.primaries == OutputColorPrimaries::BT709 &&
                 contracts.target.transfer == OutputColorTransfer::SDR &&
                 !contracts.target.minimumLuminanceNits &&
                 !contracts.target.peakLuminanceNits &&
                 contracts.target.luminanceSource == HdrOutputLuminanceSource::NONE)) &&
               contracts.gui.encoding == GuiCompositeEncoding::SDR_DIRECT &&
               !contracts.metadata.staticMetadata.masteringDisplay &&
               !contracts.metadata.staticMetadata.contentLight;
      case OutputSurfaceEncoding::PQ:
        return contracts.metadata.primaries == OutputColorPrimaries::BT2020 &&
               (!contracts.videoRenderTargetRequired ||
                (contracts.target.encoding == OutputEncoding::PQ_BT2020 &&
                 contracts.target.primaries == OutputColorPrimaries::BT2020 &&
                 contracts.target.transfer == OutputColorTransfer::PQ &&
                 contracts.target.peakLuminanceNits &&
                 *contracts.target.peakLuminanceNits > 0.0F &&
                 contracts.target.luminanceSource != HdrOutputLuminanceSource::NONE)) &&
               contracts.gui.encoding == GuiCompositeEncoding::SDR_IN_PQ;
      case OutputSurfaceEncoding::HLG:
        return contracts.metadata.primaries == OutputColorPrimaries::BT2020 &&
               (!contracts.videoRenderTargetRequired ||
                (contracts.target.encoding == OutputEncoding::HLG_BT2020 &&
                 contracts.target.primaries == OutputColorPrimaries::BT2020 &&
                 contracts.target.transfer == OutputColorTransfer::HLG)) &&
               contracts.gui.encoding == GuiCompositeEncoding::SDR_IN_HLG;
    }
    return false;
  };
  return contracts.surface.encoding == contracts.metadata.encoding &&
         contracts.metadata.transfer == expectedTransfer(contracts.surface.encoding) &&
         targetMatches();
}

bool SameAuthorization(const OutputPresentationAuthorization& left,
                       const OutputPresentationAuthorization& right)
{
  return left.owner == right.owner && left.runtimeOutputRequest == right.runtimeOutputRequest &&
         left.identity.epoch == right.identity.epoch &&
         left.identity.sequence == right.identity.sequence &&
         left.identity.timelineGeneration == right.identity.timelineGeneration &&
         left.handle == right.handle && left.rendererGeneration == right.rendererGeneration &&
         left.displayGeneration == right.displayGeneration &&
         left.settingsGeneration == right.settingsGeneration && left.targetUse == right.targetUse;
}

bool SameToken(const std::optional<OutputResourceToken>& left,
               const std::optional<OutputResourceToken>& right)
{
  return left && right && left->generation == right->generation;
}

bool SameRequirement(const std::optional<OutputResourceRequirement>& left,
                     const std::optional<OutputResourceRequirement>& right)
{
  if (left.has_value() != right.has_value())
    return false;
  if (!left)
    return true;
  return left->state == right->state && left->token == right->token;
}

uint64_t RequestGeneration(const OutputPresentationAuthorization& authorization)
{
  return authorization.runtimeOutputRequest ? authorization.runtimeOutputRequest->generation : 0;
}

bool SamePlanValue(const PhysicalActivationPlan& left, const PhysicalActivationPlan& right)
{
  return left.generation == right.generation && left.correlation == right.correlation &&
         left.requestGeneration == right.requestGeneration &&
         left.predecessorOutputGeneration == right.predecessorOutputGeneration &&
         left.predecessorOwnerIdentity == right.predecessorOwnerIdentity &&
         left.predecessorSurfaceToken == right.predecessorSurfaceToken &&
         left.predecessorTargetUse == right.predecessorTargetUse &&
         left.candidateTargetUse == right.candidateTargetUse &&
         left.predecessorRuntimeGeneration == right.predecessorRuntimeGeneration &&
         left.candidateRuntimeGeneration == right.candidateRuntimeGeneration &&
         left.predecessorRuntimeIdentity == right.predecessorRuntimeIdentity &&
         left.candidateRuntimeIdentity == right.candidateRuntimeIdentity &&
         SameRequirement(left.candidateRuntimeOutputTarget,
                         right.candidateRuntimeOutputTarget) &&
         HasSameVideoOutputContracts(left.predecessorContracts, right.predecessorContracts) &&
         HasSameVideoOutputContracts(left.candidateContracts, right.candidateContracts) &&
         left.destructiveActivationRequired == right.destructiveActivationRequired &&
         left.expectedDisposition == right.expectedDisposition;
}

const std::optional<OutputResourceToken>& Token(const OutputResourceTokens& resources,
                                                OutputResourceKind kind)
{
  static const std::optional<OutputResourceToken> noToken;
  switch (kind)
  {
    case OutputResourceKind::SURFACE:
      return resources.surface;
    case OutputResourceKind::METADATA:
      return resources.metadata.token;
    case OutputResourceKind::RENDER_TARGET:
      return resources.target.token;
    case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
      return resources.runtimeOutputTarget ? resources.runtimeOutputTarget->token : noToken;
    case OutputResourceKind::GUI_COMPOSITE:
      return resources.gui.token;
  }
  return resources.surface;
}

const RetiringOutputResource& Resource(const RetiringOutputRecord& record, OutputResourceKind kind)
{
  switch (kind)
  {
    case OutputResourceKind::SURFACE:
      return record.surface;
    case OutputResourceKind::METADATA:
      return record.metadata;
    case OutputResourceKind::RENDER_TARGET:
      return record.target;
    case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
      return record.runtimeOutputTarget;
    case OutputResourceKind::GUI_COMPOSITE:
      return record.gui;
  }
  return record.surface;
}

RetiringOutputResource MakeRetiringResource(const std::optional<OutputResourceToken>& token)
{
  return {token, token ? OutputResourceRetirementState::PENDING
                       : OutputResourceRetirementState::NOT_REQUIRED};
}

RetiringOutputResource* Resource(RetiringOutputRecord& record, OutputResourceKind kind)
{
  switch (kind)
  {
    case OutputResourceKind::SURFACE:
      return &record.surface;
    case OutputResourceKind::METADATA:
      return &record.metadata;
    case OutputResourceKind::RENDER_TARGET:
      return &record.target;
    case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
      return &record.runtimeOutputTarget;
    case OutputResourceKind::GUI_COMPOSITE:
      return &record.gui;
  }
  return nullptr;
}
} // namespace

VideoOutputCoordinator::VideoOutputCoordinator(OutputCoordinatorGenerationState generations)
  : m_transitionGeneration(generations.transitionGeneration),
    m_outputGeneration(generations.outputGeneration),
    m_activationAttemptGeneration(generations.activationAttemptGeneration),
    m_resourceTokenGeneration(generations.resourceTokenGeneration),
    m_activeOwnerGeneration(generations.activeOwnerGeneration),
    m_coordinatorLifetimeIdentity(generations.coordinatorLifetimeIdentity)
{
  if (!m_coordinatorLifetimeIdentity.IsValid())
  {
    const auto identity = AllocateCoordinatorLifetimeIdentity();
    if (identity)
      m_coordinatorLifetimeIdentity = *identity;
  }
}

std::optional<OutputTransitionCorrelation> VideoOutputCoordinator::Correlate(
    uint64_t transitionGeneration) const
{
  if (!m_coordinatorLifetimeIdentity.IsValid() || transitionGeneration == 0)
    return std::nullopt;
  const bool pending = m_pending && m_pending->transitionGeneration == transitionGeneration;
  const bool active = m_active && m_active->transitionGeneration == transitionGeneration;
  if (!pending && !active)
    return std::nullopt;
  return OutputTransitionCorrelation{m_coordinatorLifetimeIdentity, transitionGeneration};
}

bool OutputPresentationAuthorization::IsValid() const
{
  if (owner == OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST)
    return runtimeOutputRequest && runtimeOutputRequest->IsValid() && targetUse &&
           targetUse->IsValid() && !identity.IsValid() && identity.timelineGeneration == 0 &&
           rendererGeneration == 0 && displayGeneration == 0 && settingsGeneration == 0;
  if (rendererGeneration == 0 || displayGeneration == 0 || settingsGeneration == 0)
    return false;
  if (runtimeOutputRequest)
    return false;
  if (owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL)
    return !identity.IsValid() && identity.timelineGeneration == 0 &&
           handle.IsReservedPresentation();
  return identity.IsValid() && identity.timelineGeneration != 0 && handle.index >= 0 &&
         handle.HasGeneration();
}

bool HasSamePhysicalOutputSurfaceContract(const PhysicalOutputSurfaceContract& left,
                                          const PhysicalOutputSurfaceContract& right)
{
  return left.encoding == right.encoding && left.channelDepth == right.channelDepth &&
         left.range == right.range;
}

bool HasSameOutputImageDescriptionContract(const OutputImageDescriptionContract& left,
                                           const OutputImageDescriptionContract& right)
{
  return left.encoding == right.encoding && left.primaries == right.primaries &&
         left.transfer == right.transfer && left.range == right.range &&
         left.linearSdrReferenceWhiteNits == right.linearSdrReferenceWhiteNits &&
         left.linearHdrBt2020 == right.linearHdrBt2020 &&
         HasSameStaticHdrMetadata(left.staticMetadata, right.staticMetadata);
}

bool HasSameVideoRenderTargetContract(const VideoRenderTargetContract& left,
                                      const VideoRenderTargetContract& right)
{
  return left.encoding == right.encoding && left.primaries == right.primaries &&
         left.transfer == right.transfer && left.range == right.range &&
         SameOptionalFloat(left.minimumLuminanceNits, right.minimumLuminanceNits) &&
         SameOptionalFloat(left.peakLuminanceNits, right.peakLuminanceNits) &&
         left.luminanceSource == right.luminanceSource && left.width == right.width &&
         left.height == right.height && left.format == right.format &&
         left.executionContextGeneration == right.executionContextGeneration;
}

bool HasSameGuiCompositeContract(const GuiCompositeContract& left,
                                 const GuiCompositeContract& right)
{
  return left.encoding == right.encoding &&
         left.sdrReferenceWhiteNits == right.sdrReferenceWhiteNits && left.range == right.range;
}

bool HasSameVideoOutputContracts(const VideoOutputContracts& left,
                                 const VideoOutputContracts& right)
{
  return HasSamePhysicalOutputSurfaceContract(left.surface, right.surface) &&
         HasSameOutputImageDescriptionContract(left.metadata, right.metadata) &&
         left.participants == right.participants &&
         left.videoRenderTargetRequired == right.videoRenderTargetRequired &&
         left.outputWidth == right.outputWidth && left.outputHeight == right.outputHeight &&
         left.executionContextGeneration == right.executionContextGeneration &&
         (!left.videoRenderTargetRequired ||
          HasSameVideoRenderTargetContract(left.target, right.target)) &&
         HasSameGuiCompositeContract(left.gui, right.gui);
}

bool HasSameGuiGeometryReplacementContracts(const VideoOutputContracts& predecessor,
                                            const VideoOutputContracts& successor)
{
  // Geometry is the sole semantic difference admitted by this path. Its caller has already
  // established exact, PRESENTED-backed drawable succession; keep every colour, metadata,
  // participant, target requirement, and execution-context field identical.
  return predecessor.participants == OutputParticipantComposition::GUI_ONLY &&
         successor.participants == OutputParticipantComposition::GUI_ONLY &&
         !predecessor.videoRenderTargetRequired && !successor.videoRenderTargetRequired &&
         predecessor.outputWidth != 0 && predecessor.outputHeight != 0 &&
         successor.outputWidth != 0 && successor.outputHeight != 0 &&
         HasSamePhysicalOutputSurfaceContract(predecessor.surface, successor.surface) &&
         HasSameOutputImageDescriptionContract(predecessor.metadata, successor.metadata) &&
         predecessor.executionContextGeneration == successor.executionContextGeneration &&
         HasSameGuiCompositeContract(predecessor.gui, successor.gui);
}

VideoOutputContractChangePlan ClassifyVideoOutputContractChange(
    const VideoOutputContracts& active, const VideoOutputContracts& requested)
{
  const bool genericGuiTargetChanged =
      active.outputWidth != requested.outputWidth || active.outputHeight != requested.outputHeight ||
      active.executionContextGeneration != requested.executionContextGeneration;
  const bool guiResourceChanged =
      requested.participants == OutputParticipantComposition::GUI_ONLY &&
      genericGuiTargetChanged &&
                                  requested.gui.encoding != GuiCompositeEncoding::SDR_DIRECT;
  return {HasSamePhysicalOutputSurfaceContract(active.surface, requested.surface)
              ? OutputContractAction::NONE
              : OutputContractAction::TRANSITION_SURFACE,
          HasSameOutputImageDescriptionContract(active.metadata, requested.metadata)
              ? OutputContractAction::NONE
              : OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
          (active.videoRenderTargetRequired == requested.videoRenderTargetRequired &&
           (!active.videoRenderTargetRequired ||
            HasSameVideoRenderTargetContract(active.target, requested.target)))
              ? OutputContractAction::NONE
              : OutputContractAction::REBUILD_RENDER_TARGET,
          (!guiResourceChanged &&
           HasSameGuiCompositeContract(active.gui, requested.gui))
              ? OutputContractAction::NONE
              : OutputContractAction::UPDATE_GUI_COMPOSITE};
}

std::optional<uint64_t> NextOutputCoordinatorGeneration(uint64_t current)
{
  if (current == std::numeric_limits<uint64_t>::max())
    return std::nullopt;
  return current + 1;
}

bool RetiringOutputRecord::IsTerminallyComplete() const
{
  const auto complete = [](const RetiringOutputResource& resource)
  {
    return resource.state == OutputResourceRetirementState::NOT_REQUIRED ||
           resource.state == OutputResourceRetirementState::COMPLETE;
  };
  return complete(surface) && complete(metadata) && complete(target) &&
         complete(runtimeOutputTarget) && complete(gui);
}

std::optional<uint64_t> VideoOutputCoordinator::AllocateTransitionGeneration()
{
  const auto next = NextOutputCoordinatorGeneration(m_transitionGeneration);
  if (next)
    m_transitionGeneration = *next;
  return next;
}

std::optional<uint64_t> VideoOutputCoordinator::AllocateOutputGeneration()
{
  const auto next = NextOutputCoordinatorGeneration(m_outputGeneration);
  if (next)
    m_outputGeneration = *next;
  return next;
}

std::optional<uint64_t> VideoOutputCoordinator::AllocateActivationAttemptGeneration()
{
  const auto next = NextOutputCoordinatorGeneration(m_activationAttemptGeneration);
  if (next)
    m_activationAttemptGeneration = *next;
  return next;
}

std::optional<OutputResourceToken> VideoOutputCoordinator::AllocateResourceToken()
{
  const auto next = NextOutputCoordinatorGeneration(m_resourceTokenGeneration);
  if (!next)
    return std::nullopt;
  m_resourceTokenGeneration = *next;
  return OutputResourceToken{*next};
}

std::optional<OutputActiveOwnerIdentity> VideoOutputCoordinator::AllocateActiveOwnerIdentity()
{
  const auto next = NextOutputCoordinatorGeneration(m_activeOwnerGeneration);
  if (!next)
    return std::nullopt;
  m_activeOwnerGeneration = *next;
  return OutputActiveOwnerIdentity{*next};
}

OutputCoordinatorResult VideoOutputCoordinator::BeginFinalShutdownRetirement(
    OutputActiveOwnerIdentity ownerIdentity)
{
  if (!ownerIdentity.IsValid())
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  if (!m_active)
  {
    // A second shutdown progression must not create a second retirement record.
    const auto found = std::find_if(m_retiring.begin(), m_retiring.end(),
                                    [ownerIdentity](const auto& record)
                                    { return record.ownerIdentity == ownerIdentity; });
    return {found != m_retiring.end() ? OutputCoordinatorResultCode::RETIREMENT_UPDATED
                                     : OutputCoordinatorResultCode::STALE_TRANSITION};
  }
  if (m_active->ownerIdentity != ownerIdentity || m_preparedActivation)
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};

  const auto& resources = m_active->resources;
  // A destructive activation that was abandoned leaves this active owner with its surface
  // already destroyed and its SURFACE binding terminal: PREVIOUS_SURFACE_DESTROYED is that exact
  // record. Final shutdown retires its remaining tokens; only a drawable owner must still hold a
  // live surface token.
  const bool surfaceAlreadyDestroyed =
      m_active->physicalAvailability ==
          ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED &&
      !resources.surface;
  if (!surfaceAlreadyDestroyed && (!resources.surface || !resources.surface->IsValid()))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  try
  {
    m_retiring.reserve(m_retiring.size() + 1);
  }
  catch (...)
  {
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  }
  // Preserve current output owner, exact tokens, presentation correlation and output generation.
  // The terminal conditions are still checked by CompleteRetiringResource for each kind.
  RetireResources(0, resources, m_active->outputGeneration, m_active->targetUse, ownerIdentity);
  m_active.reset();
  return {OutputCoordinatorResultCode::RETIREMENT_UPDATED};
}

void VideoOutputCoordinator::RetireResources(uint64_t retirementGeneration,
                                             const OutputResourceTokens& resources,
                                             std::optional<uint64_t> outputGeneration,
                                             std::optional<PresentationTargetUseCorrelation> targetUse,
                                             OutputActiveOwnerIdentity ownerIdentity)
{
  if (!Token(resources, OutputResourceKind::SURFACE) &&
      !Token(resources, OutputResourceKind::METADATA) &&
      !Token(resources, OutputResourceKind::RENDER_TARGET) &&
      !Token(resources, OutputResourceKind::RUNTIME_OUTPUT_TARGET) &&
      !Token(resources, OutputResourceKind::GUI_COMPOSITE))
    return;
  m_retiring.push_back(
      {retirementGeneration, outputGeneration, targetUse, RetiringOutputState::PENDING,
       MakeRetiringResource(Token(resources, OutputResourceKind::SURFACE)),
       MakeRetiringResource(Token(resources, OutputResourceKind::METADATA)),
       MakeRetiringResource(Token(resources, OutputResourceKind::RENDER_TARGET)),
       MakeRetiringResource(Token(resources, OutputResourceKind::RUNTIME_OUTPUT_TARGET)),
       MakeRetiringResource(Token(resources, OutputResourceKind::GUI_COMPOSITE)), ownerIdentity});
}

PresentationTargetRetirementEvidenceState
VideoOutputCoordinator::ObservePresentationTargetOutputRetirement(
    const PresentationTargetUseCorrelation& target) const
{
  if (!target.IsValid())
    return PresentationTargetRetirementEvidenceState::UNKNOWN;

  if (m_active && m_active->targetUse == target)
  {
    const auto& requirement = m_active->resources.target;
    if (requirement.state == OutputResourceRequirementState::NOT_REQUIRED)
      return PresentationTargetRetirementEvidenceState::COMPLETE;
    return requirement.HasToken() ? PresentationTargetRetirementEvidenceState::OUTSTANDING
                                 : PresentationTargetRetirementEvidenceState::UNKNOWN;
  }

  if (m_pending && m_pending->authorization.targetUse == target)
  {
    const auto& requirement = m_pending->preparedResources.target;
    if (requirement.state == OutputResourceRequirementState::NOT_REQUIRED)
      return PresentationTargetRetirementEvidenceState::COMPLETE;
    return requirement.HasToken() ? PresentationTargetRetirementEvidenceState::OUTSTANDING
                                 : PresentationTargetRetirementEvidenceState::UNKNOWN;
  }

  bool found{false};
  for (const auto& record : m_retiring)
  {
    if (!record.targetUse || *record.targetUse != target)
      continue;
    found = true;
    if (record.target.state == OutputResourceRetirementState::NOT_REQUIRED)
      continue;
    if (!record.target.token)
      return PresentationTargetRetirementEvidenceState::UNKNOWN;
    if (record.target.state == OutputResourceRetirementState::PENDING)
      return PresentationTargetRetirementEvidenceState::OUTSTANDING;
    if (record.target.state == OutputResourceRetirementState::FAILED)
      return PresentationTargetRetirementEvidenceState::UNKNOWN;
  }
  if (!found)
    return PresentationTargetRetirementEvidenceState::COMPLETE;
  return PresentationTargetRetirementEvidenceState::COMPLETE;
}

void VideoOutputCoordinator::CancelPendingForReplacement()
{
  if (!m_pending)
    return;
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(m_pending->transitionGeneration);
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_pending.reset();
  // The plan is reversible intent for this exact pending tuple. Replacing that tuple revokes
  // the plan without changing physical truth.
  m_physicalActivationPlan.reset();
  LogStateMutation("cancel-pending-for-replacement", correlation, "CANCELLED", before,
                   SnapshotState(m_active, m_pending));
}

OutputCoordinatorResult VideoOutputCoordinator::PreparePhysicalActivationPlan(
    OutputTransitionCorrelation correlation,
    PhysicalActivationPlan& plan,
    PhysicalActivationPlanContext context)
{
  plan = {};
  if (m_preparedActivation || !m_pending || m_pending->state != PendingOutputState::READY ||
      correlation != Correlate(m_pending->transitionGeneration).value_or(
                         OutputTransitionCorrelation{}))
  {
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            correlation.transitionGeneration, std::nullopt, std::nullopt,
            OutputTransitionFailure::NONE, std::nullopt,
            PhysicalActivationPlanRejection::COORDINATOR_STATE};
  }

  if (m_physicalActivationPlan && IsPhysicalActivationPlanCurrent(*m_physicalActivationPlan))
  {
    if (m_physicalActivationPlan->predecessorRuntimeIdentity != context.predecessorRuntime ||
        m_physicalActivationPlan->candidateRuntimeIdentity != context.candidateRuntime)
    {
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
              correlation.transitionGeneration, std::nullopt, std::nullopt,
              OutputTransitionFailure::NONE, std::nullopt,
              PhysicalActivationPlanRejection::RUNTIME_LINEAGE_MISMATCH};
    }
    plan = *m_physicalActivationPlan;
    return {OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED,
            correlation.transitionGeneration};
  }

  const auto generation = NextOutputCoordinatorGeneration(m_physicalActivationPlanGeneration);
  if (!generation)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED,
            correlation.transitionGeneration};

  if ((context.predecessorRuntime && !context.predecessorRuntime->IsValid()) ||
      (context.candidateRuntime && !context.candidateRuntime->IsValid()) ||
      ((context.predecessorRuntime || context.candidateRuntime) &&
       (context.predecessorRuntime.has_value() != static_cast<bool>(m_active) ||
        !context.candidateRuntime)))
  {
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            correlation.transitionGeneration, std::nullopt, std::nullopt,
            OutputTransitionFailure::NONE, std::nullopt,
            PhysicalActivationPlanRejection::INVALID_RUNTIME_CONTEXT};
  }

  const bool surfaceChanges =
      !m_active || !HasSamePhysicalOutputSurfaceContract(m_active->contracts.surface,
                                                         m_pending->contracts.surface);
  PhysicalActivationPlan prepared;
  prepared.generation = *generation;
  prepared.correlation = correlation;
  prepared.requestGeneration = RequestGeneration(m_pending->authorization);
  prepared.predecessorOutputGeneration = m_active ? m_active->outputGeneration : 0;
  prepared.predecessorOwnerIdentity = m_active ? m_active->ownerIdentity
                                               : OutputActiveOwnerIdentity{};
  prepared.predecessorSurfaceToken = m_active ? m_active->resources.surface : std::nullopt;
  prepared.predecessorTargetUse = m_active ? m_active->targetUse : std::nullopt;
  prepared.candidateTargetUse = m_pending->authorization.targetUse;
  prepared.predecessorRuntimeGeneration = m_active
                                              ? m_active->contracts.executionContextGeneration
                                              : 0;
  prepared.candidateRuntimeGeneration = m_pending->contracts.executionContextGeneration;
  prepared.predecessorRuntimeIdentity = context.predecessorRuntime;
  prepared.candidateRuntimeIdentity = context.candidateRuntime;
  prepared.candidateRuntimeOutputTarget = m_pending->preparedResources.runtimeOutputTarget;
  if (m_active)
    prepared.predecessorContracts = m_active->contracts;
  prepared.candidateContracts = m_pending->contracts;
  prepared.destructiveActivationRequired = surfaceChanges;
  prepared.expectedDisposition = surfaceChanges
                                    ? (m_active ? PreviousSurfaceDisposition::DESTROYED
                                                : PreviousSurfaceDisposition::NOT_PRESENT)
                                    : PreviousSurfaceDisposition::PRESERVED;
  m_physicalActivationPlanGeneration = *generation;
  m_physicalActivationPlan = prepared;
  plan = std::move(prepared);
  return {OutputCoordinatorResultCode::ACTIVATION_PLAN_PREPARED,
          correlation.transitionGeneration};
}

bool VideoOutputCoordinator::IsPhysicalActivationPlanCurrent(
    const PhysicalActivationPlan& plan) const noexcept
{
  if (!plan.IsValid() || !m_physicalActivationPlan ||
      !SamePlanValue(plan, *m_physicalActivationPlan) || m_preparedActivation || !m_pending ||
      plan.correlation != Correlate(m_pending->transitionGeneration).value_or(
                              OutputTransitionCorrelation{}) ||
      m_pending->state == PendingOutputState::ACTIVATION_FAILED_PRESERVED)
    return false;

  const bool surfaceChanges =
      !m_active || !HasSamePhysicalOutputSurfaceContract(m_active->contracts.surface,
                                                         m_pending->contracts.surface);
  if (surfaceChanges != plan.destructiveActivationRequired ||
      plan.requestGeneration != RequestGeneration(m_pending->authorization) ||
      plan.candidateTargetUse != m_pending->authorization.targetUse ||
      plan.candidateRuntimeGeneration != m_pending->contracts.executionContextGeneration ||
      !SameRequirement(plan.candidateRuntimeOutputTarget,
                       m_pending->preparedResources.runtimeOutputTarget) ||
      !HasSameVideoOutputContracts(plan.candidateContracts, m_pending->contracts))
    return false;

  if (m_active)
  {
    const bool surfaceMatches =
        m_active->resources.surface == plan.predecessorSurfaceToken ||
        (m_pending->destructiveActivation &&
         m_pending->destructiveActivation->terminalPreviousSurfaceToken ==
             plan.predecessorSurfaceToken);
    if (!surfaceMatches || m_active->outputGeneration != plan.predecessorOutputGeneration ||
        m_active->ownerIdentity != plan.predecessorOwnerIdentity ||
        m_active->targetUse != plan.predecessorTargetUse ||
        m_active->contracts.executionContextGeneration != plan.predecessorRuntimeGeneration ||
        !HasSameVideoOutputContracts(plan.predecessorContracts, m_active->contracts))
      return false;
  }
  else if (plan.predecessorOutputGeneration != 0 || plan.predecessorOwnerIdentity.IsValid() ||
           plan.predecessorSurfaceToken || plan.predecessorTargetUse ||
           plan.predecessorRuntimeGeneration != 0)
    return false;

  if (m_pending->state == PendingOutputState::READY)
    return !m_pending->destructiveActivation;
  if (m_pending->state == PendingOutputState::ACTIVATING)
    return plan.destructiveActivationRequired && m_pending->destructiveActivation &&
           m_pending->destructiveActivation->physicalActivationPlanGeneration == plan.generation &&
           !m_pending->destructiveActivation->previousSurface;
  if (m_pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED)
    return plan.destructiveActivationRequired && m_pending->destructiveActivation &&
           m_pending->destructiveActivation->physicalActivationPlanGeneration == plan.generation &&
           m_pending->destructiveActivation->previousSurface == plan.expectedDisposition;
  return false;
}

const char* VideoOutputCoordinator::PhysicalActivationPlanStaleReason(
    const PhysicalActivationPlan& plan) const noexcept
{
  if (!plan.IsValid()) return "PLAN_INVALID";
  if (!m_physicalActivationPlan) return "COORDINATOR_PLAN_ABSENT";
  if (!SamePlanValue(plan, *m_physicalActivationPlan)) return "PLAN_VALUE_MISMATCH";
  if (m_preparedActivation) return "PREPARED_ACTIVATION_PRESENT";
  if (!m_pending) return "PENDING_ABSENT";
  if (plan.correlation !=
      Correlate(m_pending->transitionGeneration).value_or(OutputTransitionCorrelation{}))
    return "CORRELATION_MISMATCH";
  if (m_pending->state == PendingOutputState::ACTIVATION_FAILED_PRESERVED)
    return "PENDING_ACTIVATION_FAILED";
  const bool surfaceChanges =
      !m_active || !HasSamePhysicalOutputSurfaceContract(m_active->contracts.surface,
                                                         m_pending->contracts.surface);
  if (surfaceChanges != plan.destructiveActivationRequired) return "DESTRUCTIVE_CLASS_CHANGED";
  if (plan.requestGeneration != RequestGeneration(m_pending->authorization))
    return "REQUEST_GENERATION_CHANGED";
  if (plan.candidateTargetUse != m_pending->authorization.targetUse)
    return "CANDIDATE_TARGET_USE_CHANGED";
  if (plan.candidateRuntimeGeneration != m_pending->contracts.executionContextGeneration)
    return "CANDIDATE_RUNTIME_GENERATION_CHANGED";
  if (!SameRequirement(plan.candidateRuntimeOutputTarget,
                       m_pending->preparedResources.runtimeOutputTarget))
    return "CANDIDATE_RUNTIME_OUTPUT_TARGET_CHANGED";
  if (!HasSameVideoOutputContracts(plan.candidateContracts, m_pending->contracts))
    return "CANDIDATE_CONTRACTS_CHANGED";
  if (m_active)
  {
    const bool surfaceMatches =
        m_active->resources.surface == plan.predecessorSurfaceToken ||
        (m_pending->destructiveActivation &&
         m_pending->destructiveActivation->terminalPreviousSurfaceToken ==
             plan.predecessorSurfaceToken);
    if (!surfaceMatches) return "PREDECESSOR_SURFACE_TOKEN_CHANGED";
    if (m_active->outputGeneration != plan.predecessorOutputGeneration)
      return "PREDECESSOR_OUTPUT_GENERATION_CHANGED";
    if (m_active->ownerIdentity != plan.predecessorOwnerIdentity)
      return "PREDECESSOR_OWNER_CHANGED";
    if (m_active->targetUse != plan.predecessorTargetUse) return "PREDECESSOR_TARGET_USE_CHANGED";
    if (m_active->contracts.executionContextGeneration != plan.predecessorRuntimeGeneration)
      return "PREDECESSOR_RUNTIME_GENERATION_CHANGED";
    if (!HasSameVideoOutputContracts(plan.predecessorContracts, m_active->contracts))
      return "PREDECESSOR_CONTRACTS_CHANGED";
  }
  else if (plan.predecessorOutputGeneration != 0 || plan.predecessorOwnerIdentity.IsValid() ||
           plan.predecessorSurfaceToken || plan.predecessorTargetUse ||
           plan.predecessorRuntimeGeneration != 0)
    return "PREDECESSOR_EXPECTED_BUT_NO_ACTIVE";
  if (m_pending->state == PendingOutputState::READY)
    return m_pending->destructiveActivation ? "READY_WITH_DESTRUCTIVE_RECORD" : "CURRENT";
  if (m_pending->state == PendingOutputState::ACTIVATING) return "ACTIVATING_STATE_CHECK";
  if (m_pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED)
    return "PREVIOUS_SURFACE_DESTROYED_STATE_CHECK";
  return "PENDING_STATE_NOT_ACTIVATABLE";
}

bool VideoOutputCoordinator::RevokePhysicalActivationPlan(
    const PhysicalActivationPlan& plan) noexcept
{
  if (!IsPhysicalActivationPlanCurrent(plan) || !m_pending ||
      m_pending->state != PendingOutputState::READY)
    return false;
  m_physicalActivationPlan.reset();
  return true;
}

OutputCoordinatorResult VideoOutputCoordinator::Request(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputContracts& contracts,
    uint64_t deadline,
    bool forceSuccessor)
{
  // A prepared activation owns the next authoritative tuple. Do not let a concurrent request
  // silently invalidate its ticket; the integration transaction either commits it or explicitly
  // cancels it before another transition may be admitted.
  if (m_preparedActivation)
    return {OutputCoordinatorResultCode::ACTIVATION_RESERVED,
            m_preparedActivation->ticket.transitionGeneration};
  if (!m_coordinatorLifetimeIdentity.IsValid())
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED};
  if (!authorization.IsValid())
    return {OutputCoordinatorResultCode::INVALID_AUTHORIZATION};
  if (!ValidContracts(contracts))
    return {OutputCoordinatorResultCode::INVALID_CONTRACT};

  if (authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
      (contracts.surface.encoding != OutputSurfaceEncoding::SDR ||
       contracts.metadata.encoding != OutputSurfaceEncoding::SDR ||
       (contracts.videoRenderTargetRequired &&
        contracts.target.encoding != OutputEncoding::SDR_BT709) ||
       contracts.gui.encoding != GuiCompositeEncoding::SDR_DIRECT))
    return {OutputCoordinatorResultCode::INVALID_AUTHORIZATION};

  if (authorization.owner == OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST)
  {
    const auto& request = *authorization.runtimeOutputRequest;
    const bool hdr = request.domain == KODI::WINDOWING::RuntimeOutputDomain::HDR;
    const auto& target = authorization.targetUse->targetIdentity.output;
    const auto expectedSurface = hdr ? OutputSurfaceEncoding::PQ : OutputSurfaceEncoding::SDR;
    const auto expectedPrimaries = hdr ? OutputColorPrimaries::BT2020 : OutputColorPrimaries::BT709;
    const auto expectedTransfer = hdr ? OutputColorTransfer::PQ : OutputColorTransfer::SDR;
    const auto expectedEncoding = hdr ? OutputEncoding::PQ_BT2020 : OutputEncoding::SDR_BT709;
    if (request.participants != KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY ||
        contracts.participants != OutputParticipantComposition::GUI_ONLY ||
        contracts.videoRenderTargetRequired ||
        contracts.surface.encoding != expectedSurface ||
        contracts.metadata.encoding != expectedSurface ||
        contracts.metadata.primaries != expectedPrimaries ||
        contracts.metadata.transfer != expectedTransfer ||
        target.surfaceEncoding != expectedSurface || target.primaries != expectedPrimaries ||
        target.transfer != expectedTransfer || target.targetEncoding != expectedEncoding ||
        target.range != contracts.surface.range ||
        contracts.gui.encoding != (hdr ? GuiCompositeEncoding::SDR_IN_PQ
                                       : GuiCompositeEncoding::SDR_DIRECT))
      return {OutputCoordinatorResultCode::INVALID_AUTHORIZATION};
  }

  if (m_pending && (m_pending->state == PendingOutputState::ACTIVATING ||
                    m_pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED ||
                    m_pending->state == PendingOutputState::ACTIVATION_FAILED_PRESERVED))
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS,
            m_pending->transitionGeneration,
            std::nullopt,
            std::nullopt,
            OutputTransitionFailure::NONE,
            m_pending->destructiveActivation
                ? std::optional<uint64_t>{m_pending->destructiveActivation->generation}
                : std::nullopt};

  // A forced physical successor may be semantically equal to the active output. Repeated
  // publication of that exact desired request must reuse its pending correlation before the
  // active-equivalence fast path is considered.
  if (m_pending && SameAuthorization(m_pending->authorization, authorization) &&
      HasSameVideoOutputContracts(m_pending->contracts, contracts))
  {
    OutputCoordinatorResult result{OutputCoordinatorResultCode::REQUESTED,
                                   m_pending->transitionGeneration};
    result.correlation = Correlate(m_pending->transitionGeneration);
    return result;
  }

  if (!forceSuccessor && m_active &&
      HasSameVideoOutputContracts(m_active->contracts, contracts))
  {
    const auto before = SnapshotState(m_active, m_pending);
    m_preparedActivation.reset();
    std::optional<uint64_t> cancelled;
    if (m_pending)
    {
      cancelled = m_pending->transitionGeneration;
      CancelPendingForReplacement();
    }
    m_active->authorization = authorization;
    // The active record's target use is the physical PTA correlation established by its
    // activation. A same-contract rebind that carries no target use is not evidence that the
    // physical target changed; keep the exact correlation the next physical activation plan
    // must name as its predecessor. A rebind that does carry a target use replaces it.
    if (authorization.targetUse)
      m_active->targetUse = authorization.targetUse;
    else if (m_active->targetUse)
      CLog::Log(LOGINFO,
                "OUTPUT-COORDINATOR REBOUND_ACTIVE targetUse=RETAINED reason=REQUEST_WITHOUT_TARGET_USE "
                "targetGeneration={} outputGeneration={}",
                m_active->targetUse->targetGeneration.value, m_active->outputGeneration);
    OutputCoordinatorResult result{
        cancelled ? OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING
                  : OutputCoordinatorResultCode::REBOUND_ACTIVE,
        m_active->transitionGeneration, m_active->outputGeneration, cancelled};
    // REBOUND_ACTIVE resolves against existing ownership; its historical provenance is not a
    // pending activation correlation and must not be propagated to a new runtime transaction.
    if (before.pendingTransition != 0)
      LogStateMutation("request-rebound-active", std::nullopt,
                       cancelled ? "CANCELLED_OLDER_PENDING" : "REBOUND_ACTIVE", before,
                       SnapshotState(m_active, m_pending));
    return result;
  }

  std::optional<uint64_t> cancelled;
  if (m_pending)
    cancelled = m_pending->transitionGeneration;

  const auto generation = AllocateTransitionGeneration();
  if (!generation)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED};
  PendingOutputRecord replacement{
      *generation, PendingOutputState::REQUESTED, authorization, contracts, {}, std::nullopt,
      deadline};
  m_preparedActivation.reset();
  const auto before = SnapshotState(m_active, m_pending);
  if (m_pending)
    CancelPendingForReplacement();
  m_pending = std::move(replacement);
  OutputCoordinatorResult result{
      cancelled ? OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING
                : OutputCoordinatorResultCode::REQUESTED,
      *generation, std::nullopt, cancelled};
  result.correlation = Correlate(*generation);
  LogStateMutation("request-pending", result.correlation,
                   cancelled ? "CANCELLED_OLDER_PENDING" : "REQUESTED", before,
                   SnapshotState(m_active, m_pending));
  return result;
}

OutputCoordinatorResult VideoOutputCoordinator::AdoptExistingOutputBaseline(
    PresentationTargetUseCorrelation targetUse,
    const VideoOutputContracts& contracts,
    const OutputResourceTokens& resources)
{
  // The exact physically active baseline may be discovered after a successor has already been
  // requested. Adopting that predecessor must preserve, not promote or cancel, the pending
  // transaction.
  if (m_active || m_preparedActivation || !m_retiring.empty())
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};
  if (!m_coordinatorLifetimeIdentity.IsValid() || !targetUse.IsValid())
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  if (!ValidContracts(contracts))
    return {OutputCoordinatorResultCode::INVALID_CONTRACT};
  const auto& output = targetUse.targetIdentity.output;
  if (output.surfaceEncoding != contracts.surface.encoding ||
      output.primaries != contracts.metadata.primaries ||
      output.transfer != contracts.metadata.transfer || output.range != contracts.surface.range)
    return {OutputCoordinatorResultCode::INVALID_CONTRACT};
  if (!resources.surface || !resources.surface->IsValid() ||
      !resources.runtimeOutputTarget || !resources.runtimeOutputTarget->IsWellFormed() ||
      resources.runtimeOutputTarget->state != OutputResourceRequirementState::READY ||
      resources.target.state != OutputResourceRequirementState::NOT_REQUIRED ||
      !resources.metadata.IsWellFormed() || !resources.gui.IsWellFormed())
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};

  constexpr OutputResourceKind kinds[]{OutputResourceKind::SURFACE,
                                       OutputResourceKind::METADATA,
                                       OutputResourceKind::RENDER_TARGET,
                                       OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                       OutputResourceKind::GUI_COMPOSITE};
  for (size_t i = 0; i < std::size(kinds); ++i)
  {
    const auto& token = Token(resources, kinds[i]);
    if (token && !token->IsValid())
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
    for (size_t j = i + 1; token && j < std::size(kinds); ++j)
    {
      if (SameToken(token, Token(resources, kinds[j])))
        return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP};
    }
  }

  const auto outputGeneration = AllocateOutputGeneration();
  const auto ownerIdentity = AllocateActiveOwnerIdentity();
  if (!outputGeneration || !ownerIdentity)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED};

  ActiveOutputRecord baseline;
  baseline.outputGeneration = *outputGeneration;
  baseline.transitionGeneration = 0;
  baseline.targetUse = targetUse;
  baseline.contracts = contracts;
  baseline.resources = resources;
  baseline.physicalAvailability = ActiveOutputRecord::PhysicalAvailability::DRAWABLE;
  baseline.ownerIdentity = *ownerIdentity;
  baseline.transitionProvenance.reset();
  const auto before = SnapshotState(m_active, m_pending);
  m_active = std::move(baseline);
  LogStateMutation("adopt-existing-baseline", std::nullopt, "ADOPTED_BASELINE",
                   before, SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::ADOPTED_BASELINE, 0, *outputGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::ReplacePresentedGuiSdrBaseline(
    PresentationTargetUseCorrelation predecessor,
    PresentationTargetUseCorrelation successor,
    const VideoOutputContracts& contracts,
    const OutputResourceTokens& resources)
{
  return ReplacePresentedGuiBaseline(predecessor, successor, contracts, resources, false);
}

OutputCoordinatorResult VideoOutputCoordinator::ReplacePresentedGuiGeometryBaseline(
    PresentationTargetUseCorrelation predecessor,
    PresentationTargetUseCorrelation successor,
    const VideoOutputContracts& contracts,
    const OutputResourceTokens& resources)
{
  return ReplacePresentedGuiBaseline(predecessor, successor, contracts, resources, true);
}

OutputCoordinatorResult VideoOutputCoordinator::ReplacePresentedGuiBaseline(
    PresentationTargetUseCorrelation predecessor,
    PresentationTargetUseCorrelation successor,
    const VideoOutputContracts& contracts,
    const OutputResourceTokens& resources,
    bool geometryOnly)
{
  // Only semantic ownership changes here. The host independently committed exact
  // physical PTA promotion from the successor's own PRESENTED acknowledgement.
  // A prepared correlated activation or destructive candidate must not be displaced.
  if (!m_active || !m_active->IsDrawable() || !m_active->targetUse ||
      *m_active->targetUse != predecessor || m_preparedActivation ||
      (m_pending && (m_pending->destructiveActivation ||
                     (m_pending->state != PendingOutputState::REQUESTED &&
                      m_pending->state != PendingOutputState::READY))))
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};

  const auto& old = *m_active;
  // A revoked correlated candidate can leave behind a plan after its prepared
  // resource was discarded. It is no longer usable (pending is REQUESTED), but
  // may coexist with the already-PRESENTED uncorrelated GUI-only successor.
  // Do not discard any still-activatable or differently-owned plan.
  const bool staleDiscardedPlan =
      m_physicalActivationPlan && m_pending &&
      m_pending->state == PendingOutputState::REQUESTED &&
      !m_pending->destructiveActivation &&
      m_physicalActivationPlan->correlation ==
          Correlate(m_pending->transitionGeneration) &&
      m_physicalActivationPlan->predecessorTargetUse == predecessor &&
      m_physicalActivationPlan->predecessorOwnerIdentity == old.ownerIdentity &&
      !IsPhysicalActivationPlanCurrent(*m_physicalActivationPlan);
  if (m_physicalActivationPlan && !staleDiscardedPlan)
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};
  const auto& oldOutput = predecessor.targetIdentity.output;
  const auto& successorOutput = successor.targetIdentity.output;
  auto expectedSuccessorIdentity = predecessor.targetIdentity;
  if (geometryOnly)
    expectedSuccessorIdentity.drawable = successor.targetIdentity.drawable;
  const bool exactGeometryRelation =
      geometryOnly && predecessor.targetIdentity.drawable !=
                           successor.targetIdentity.drawable &&
      expectedSuccessorIdentity == successor.targetIdentity;
  const bool exactSdrReplacementRelation =
      !geometryOnly && predecessor.targetIdentity == successor.targetIdentity &&
      oldOutput.surfaceEncoding == OutputSurfaceEncoding::SDR &&
      oldOutput.targetEncoding == OutputEncoding::SDR_BT709;
  // A VIDEO_GUI PQ predecessor may be replaced by a GUI_ONLY SDR successor on the same
  // physical surface/drawable. This is a semantic output-domain replacement, not geometry-only
  // replacement and not a same-contract SDR baseline refresh.
  const bool exactPqVideoToSdrGuiRelation =
      !geometryOnly &&
      predecessor.targetIdentity.surface == successor.targetIdentity.surface &&
      predecessor.targetIdentity.drawable == successor.targetIdentity.drawable &&
      oldOutput.surfaceEncoding == OutputSurfaceEncoding::PQ &&
      oldOutput.primaries == OutputColorPrimaries::BT2020 &&
      oldOutput.transfer == OutputColorTransfer::PQ &&
      oldOutput.targetEncoding == OutputEncoding::PQ_BT2020 &&
      successorOutput.surfaceEncoding == OutputSurfaceEncoding::SDR &&
      successorOutput.primaries == OutputColorPrimaries::BT709 &&
      successorOutput.transfer == OutputColorTransfer::SDR &&
      successorOutput.targetEncoding == OutputEncoding::SDR_BT709;
  const bool crossDomainVideo = exactPqVideoToSdrGuiRelation;
  const bool predecessorContractValid =
      crossDomainVideo
          ? ValidContracts(old.contracts) &&
                old.contracts.participants == OutputParticipantComposition::VIDEO_GUI &&
                old.contracts.videoRenderTargetRequired &&
                old.contracts.surface.encoding == OutputSurfaceEncoding::PQ &&
                old.contracts.metadata.encoding == OutputSurfaceEncoding::PQ &&
                old.contracts.metadata.primaries == OutputColorPrimaries::BT2020 &&
                old.contracts.metadata.transfer == OutputColorTransfer::PQ &&
                old.contracts.target.encoding == OutputEncoding::PQ_BT2020 &&
                old.contracts.gui.encoding == GuiCompositeEncoding::SDR_IN_PQ &&
                oldOutput.primaries == old.contracts.metadata.primaries &&
                oldOutput.transfer == old.contracts.metadata.transfer &&
                oldOutput.range == old.contracts.surface.range &&
                oldOutput.targetEncoding == old.contracts.target.encoding &&
                oldOutput.primaries == old.contracts.target.primaries &&
                oldOutput.transfer == old.contracts.target.transfer &&
                oldOutput.range == old.contracts.target.range &&
                old.contracts.metadata.range == oldOutput.range &&
                old.contracts.gui.range == oldOutput.range &&
                old.contracts.outputWidth == contracts.outputWidth &&
                old.contracts.outputHeight == contracts.outputHeight &&
                old.contracts.executionContextGeneration == contracts.executionContextGeneration
          : old.contracts.participants == OutputParticipantComposition::GUI_ONLY &&
                !old.contracts.videoRenderTargetRequired;
  const bool successorContractValid =
      contracts.participants == OutputParticipantComposition::GUI_ONLY &&
      !contracts.videoRenderTargetRequired && ValidContracts(contracts) &&
      contracts.surface.encoding == OutputSurfaceEncoding::SDR &&
      contracts.metadata.encoding == OutputSurfaceEncoding::SDR &&
      contracts.metadata.primaries == OutputColorPrimaries::BT709 &&
      contracts.metadata.transfer == OutputColorTransfer::SDR &&
      contracts.gui.encoding == GuiCompositeEncoding::SDR_DIRECT &&
      successorOutput.surfaceEncoding == contracts.surface.encoding &&
      successorOutput.primaries == contracts.metadata.primaries &&
      successorOutput.transfer == contracts.metadata.transfer &&
      successorOutput.range == contracts.surface.range &&
      successorOutput.targetEncoding == OutputEncoding::SDR_BT709;
  const bool contractRelation =
      crossDomainVideo ||
      (geometryOnly ? HasSameGuiGeometryReplacementContracts(old.contracts, contracts)
                    : HasSameVideoOutputContracts(old.contracts, contracts));
  if (!predecessor.IsValid() || !successor.IsValid() || predecessor == successor ||
      predecessor.targetGeneration == successor.targetGeneration ||
      !(exactGeometryRelation || exactSdrReplacementRelation || exactPqVideoToSdrGuiRelation) ||
      !predecessorContractValid || !successorContractValid || !contractRelation)
    return {OutputCoordinatorResultCode::INVALID_CONTRACT};

  if (!resources.surface || !resources.surface->IsValid() ||
      !resources.runtimeOutputTarget || !resources.runtimeOutputTarget->HasToken() ||
      resources.metadata.state != OutputResourceRequirementState::NOT_REQUIRED ||
      resources.target.state != OutputResourceRequirementState::NOT_REQUIRED ||
      resources.gui.state != OutputResourceRequirementState::NOT_REQUIRED ||
      resources.surface == resources.runtimeOutputTarget->token ||
      resources.surface == old.resources.surface ||
      (old.resources.runtimeOutputTarget &&
       resources.runtimeOutputTarget->token == old.resources.runtimeOutputTarget->token))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};

  for (const auto& retiring : m_retiring)
  {
    if ((retiring.surface.token && resources.surface == retiring.surface.token) ||
        (retiring.runtimeOutputTarget.token &&
         resources.runtimeOutputTarget->token == retiring.runtimeOutputTarget.token))
      return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP};
  }

  // Reserve before any mutation. All following operations move existing records
  // and mint fresh coordinator tokens; they cannot lose the old owner's identity.
  try
  {
    m_retiring.reserve(m_retiring.size() + 1);
  }
  catch (...)
  {
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  }
  const auto generation = AllocateOutputGeneration();
  const auto ownerIdentity = AllocateActiveOwnerIdentity();
  if (!generation || !ownerIdentity)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED};

  ActiveOutputRecord replacement;
  replacement.outputGeneration = *generation;
  replacement.transitionGeneration = 0;
  replacement.targetUse = successor;
  replacement.contracts = contracts;
  replacement.resources = resources;
  replacement.physicalAvailability = ActiveOutputRecord::PhysicalAvailability::DRAWABLE;
  replacement.ownerIdentity = *ownerIdentity;
  replacement.transitionProvenance.reset();

  const auto before = SnapshotState(m_active, m_pending);
  RetireResources(0, old.resources, old.outputGeneration, old.targetUse, old.ownerIdentity);
  m_active = std::move(replacement);
  if (staleDiscardedPlan)
    m_physicalActivationPlan.reset();
  LogStateMutation(geometryOnly ? "presented-gui-sdr-geometry-baseline-replacement"
                                : "presented-gui-sdr-baseline-replacement",
                   std::nullopt,
                   geometryOnly ? "ADOPTED_GUI_SDR_GEOMETRY_REPLACEMENT"
                                : "ADOPTED_GUI_SDR_REPLACEMENT",
                   before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT, 0, *generation};
}

bool VideoOutputCoordinator::CompleteSupersededGuiSdrPending(
    OutputTransitionCorrelation correlation,
    PresentationTargetUseCorrelation presentedTarget) noexcept
{
  // This is not a physical activation or a generic pending reset. The observer
  // supplies separate evidence that the exact candidate was cancelled and all
  // its owner bindings became terminal. Verify the coordinator half again.
  if (!correlation.IsValid() || !presentedTarget.IsValid() || !m_active ||
      !m_active->IsDrawable() || m_active->transitionGeneration != 0 ||
      m_active->transitionProvenance || m_active->targetUse != presentedTarget ||
      !m_active->resources.surface || !m_active->resources.surface->IsValid() ||
      !m_active->resources.runtimeOutputTarget ||
      !m_active->resources.runtimeOutputTarget->HasToken() || !m_pending ||
      Correlate(m_pending->transitionGeneration) != correlation ||
      m_pending->state != PendingOutputState::REQUESTED ||
      m_pending->destructiveActivation || m_preparedActivation || m_physicalActivationPlan ||
      m_pending->preparedResources != OutputResourceTokens{} ||
      m_pending->authorization.owner != OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST ||
      !m_pending->authorization.runtimeOutputRequest ||
      m_pending->authorization.runtimeOutputRequest->domain !=
          KODI::WINDOWING::RuntimeOutputDomain::SDR ||
      m_pending->authorization.runtimeOutputRequest->participants !=
          KODI::WINDOWING::RuntimeOutputParticipants::GUI_ONLY ||
      m_pending->authorization.targetUse != presentedTarget ||
      m_active->contracts.participants != OutputParticipantComposition::GUI_ONLY ||
      m_active->contracts.videoRenderTargetRequired ||
      m_active->contracts.surface.encoding != OutputSurfaceEncoding::SDR ||
      !HasSameVideoOutputContracts(m_active->contracts, m_pending->contracts))
    return false;

  // An outstanding coordinator resource retirement is not proof of a
  // cancelled lease. Retain the transition if any resource still belongs to it.
  if (std::any_of(m_retiring.begin(), m_retiring.end(), [&](const auto& record)
                  { return record.retirementGeneration == correlation.transitionGeneration; }))
    return false;

  const auto before = SnapshotState(m_active, m_pending);
  m_pending.reset();
  LogStateMutation("complete-presented-gui-sdr-pending", correlation,
                   "FULFILLED_BY_PRESENTED_BASELINE", before,
                   SnapshotState(m_active, m_pending));
  return true;
}

bool VideoOutputCoordinator::RequalifyActive() noexcept
{
  if (!GetDrawableActive())
    return false;
  if (m_pending && m_pending->destructiveActivation)
    return false;

  m_preparedActivation.reset();
  CancelPendingForReplacement();
  return true;
}

OutputCoordinatorResult VideoOutputCoordinator::MarkReady(uint64_t transitionGeneration,
                                                          const OutputResourceTokens& prerequisites)
{
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (m_pending->state != PendingOutputState::REQUESTED)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  if (prerequisites.surface)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};

  const VideoOutputContractChangePlan changes =
      m_active ? ClassifyVideoOutputContractChange(m_active->contracts, m_pending->contracts)
               : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                               OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                               OutputContractAction::REBUILD_RENDER_TARGET,
                                               OutputContractAction::UPDATE_GUI_COMPOSITE};
  const auto validForChange = [](const OutputResourceRequirement& requirement,
                                 OutputContractAction action,
                                 bool allowPhysicalReplacementWhenSemanticsMatch)
  {
    if (!requirement.IsWellFormed())
      return false;
    if (action == OutputContractAction::NONE)
    {
      if (allowPhysicalReplacementWhenSemanticsMatch)
        return true;
      // No replacement resource is supplied for an unchanged component. REQUIRED_NOT_READY is
      // the default and is harmless here because the active resource is transferred below.
      return requirement.state != OutputResourceRequirementState::READY;
    }
    return requirement.state == OutputResourceRequirementState::READY ||
           requirement.state == OutputResourceRequirementState::NOT_REQUIRED;
  };
  // Runtime-owned GUI composition graphs are candidate-scoped physical resources. The output
  // observer has already bound this GUI resource and the runtime output target to the same exact
  // candidate owner; permit that pair to replace an equivalent active GUI contract.
  const bool runtimeScopedGuiReplacement =
      changes.gui == OutputContractAction::NONE &&
      prerequisites.gui.state == OutputResourceRequirementState::READY &&
      prerequisites.runtimeOutputTarget &&
      prerequisites.runtimeOutputTarget->state == OutputResourceRequirementState::READY &&
      prerequisites.runtimeOutputTarget->HasToken();
  if (!validForChange(prerequisites.metadata, changes.metadata, true) ||
      !validForChange(prerequisites.target, changes.target, false) ||
      (!validForChange(prerequisites.gui, changes.gui, false) &&
       !runtimeScopedGuiReplacement) ||
      (prerequisites.runtimeOutputTarget &&
       (!prerequisites.runtimeOutputTarget->IsWellFormed() ||
        prerequisites.runtimeOutputTarget->state ==
            OutputResourceRequirementState::REQUIRED_NOT_READY)))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  constexpr OutputResourceKind kinds[]{OutputResourceKind::METADATA,
                                       OutputResourceKind::RENDER_TARGET,
                                       OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                       OutputResourceKind::GUI_COMPOSITE};
  for (const auto kind : kinds)
  {
    const auto& prepared = Token(prerequisites, kind);
    if ((m_active && SameToken(prepared, Token(m_active->resources, kind))) ||
        std::any_of(m_retiring.begin(), m_retiring.end(), [&](const auto& record)
                    { return SameToken(prepared, Resource(record, kind).token); }))
      return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP, transitionGeneration};
  }
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_pending->preparedResources = prerequisites;
  m_pending->state = PendingOutputState::READY;
  LogStateMutation("mark-ready", correlation, "READY", before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::READY, transitionGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::BindRuntimeOutputTarget(
    uint64_t transitionGeneration,
    OutputResourceRequirement requirement)
{
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (m_pending->state != PendingOutputState::REQUESTED &&
      m_pending->state != PendingOutputState::READY &&
      !(m_pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED &&
        m_pending->destructiveActivation &&
        m_pending->destructiveActivation->previousSurface &&
        *m_pending->destructiveActivation->previousSurface !=
            PreviousSurfaceDisposition::PRESERVED))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  if (!requirement.IsWellFormed() ||
      requirement.state == OutputResourceRequirementState::REQUIRED_NOT_READY ||
      m_pending->preparedResources.runtimeOutputTarget)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};

  if (requirement.HasToken())
  {
    const auto same = [&requirement](const std::optional<OutputResourceToken>& token)
    { return token && token->generation == requirement.token->generation; };
    constexpr OutputResourceKind kinds[]{OutputResourceKind::SURFACE,
                                         OutputResourceKind::METADATA,
                                         OutputResourceKind::RENDER_TARGET,
                                         OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                         OutputResourceKind::GUI_COMPOSITE};
    if (m_active)
    {
      for (const auto kind : kinds)
      {
        if (same(Token(m_active->resources, kind)))
          return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP,
                  transitionGeneration};
      }
    }
    for (const auto kind : kinds)
    {
      if (kind != OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
          same(Token(m_pending->preparedResources, kind)))
        return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP,
                transitionGeneration};
    }
    for (const auto& retiring : m_retiring)
    {
      for (const auto kind : kinds)
      {
        if (same(Resource(retiring, kind).token))
          return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP,
                  transitionGeneration};
      }
    }
  }
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_pending->preparedResources.runtimeOutputTarget = std::move(requirement);
  LogStateMutation("bind-runtime-output-target", correlation, "READY", before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::READY, transitionGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::ReplaceCancelledRuntimeCandidate(
    uint64_t transitionGeneration,
    uint64_t activationAttemptGeneration,
    const OutputResourceTokens& prerequisites)
{
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  const auto& destructive = m_pending->destructiveActivation;
  if (m_preparedActivation || m_pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED ||
      !destructive || destructive->generation != activationAttemptGeneration ||
      !destructive->previousSurface ||
      *destructive->previousSurface == PreviousSurfaceDisposition::PRESERVED ||
      prerequisites.surface)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};

  const auto reset = [](const OutputResourceRequirement& requirement)
  {
    return requirement.state == OutputResourceRequirementState::REQUIRED_NOT_READY &&
           !requirement.token;
  };
  const auto& previous = m_pending->preparedResources;
  const bool runtimeTargetIsCandidateBinding =
      !previous.runtimeOutputTarget ||
      (prerequisites.runtimeOutputTarget &&
       previous.runtimeOutputTarget->state == prerequisites.runtimeOutputTarget->state &&
       previous.runtimeOutputTarget->token == prerequisites.runtimeOutputTarget->token);
  if (!reset(previous.metadata) || !reset(previous.target) || !reset(previous.gui) ||
      !runtimeTargetIsCandidateBinding)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};

  const VideoOutputContractChangePlan changes =
      m_active ? ClassifyVideoOutputContractChange(m_active->contracts, m_pending->contracts)
               : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                               OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                               OutputContractAction::REBUILD_RENDER_TARGET,
                                               OutputContractAction::UPDATE_GUI_COMPOSITE};
  const auto validForChange = [](const OutputResourceRequirement& requirement,
                                 OutputContractAction action,
                                 bool allowPhysicalReplacementWhenSemanticsMatch = false)
  {
    if (!requirement.IsWellFormed())
      return false;
    if (action == OutputContractAction::NONE)
    {
      if (allowPhysicalReplacementWhenSemanticsMatch)
        return true;
      return requirement.state != OutputResourceRequirementState::READY;
    }
    return requirement.state == OutputResourceRequirementState::READY ||
           requirement.state == OutputResourceRequirementState::NOT_REQUIRED;
  };
  if (!validForChange(prerequisites.metadata, changes.metadata, true) ||
      !validForChange(prerequisites.target, changes.target) ||
      !validForChange(prerequisites.gui, changes.gui) ||
      (prerequisites.runtimeOutputTarget &&
       (!prerequisites.runtimeOutputTarget->IsWellFormed() ||
        prerequisites.runtimeOutputTarget->state ==
            OutputResourceRequirementState::REQUIRED_NOT_READY)))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};

  constexpr OutputResourceKind kinds[]{OutputResourceKind::METADATA,
                                       OutputResourceKind::RENDER_TARGET,
                                       OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                       OutputResourceKind::GUI_COMPOSITE};
  for (const auto kind : kinds)
  {
    const auto& prepared = Token(prerequisites, kind);
    if ((m_active && SameToken(prepared, Token(m_active->resources, kind))) ||
        std::any_of(m_retiring.begin(), m_retiring.end(), [&](const auto& record)
                    { return SameToken(prepared, Resource(record, kind).token); }))
      return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP, transitionGeneration};
  }
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_pending->preparedResources = prerequisites;
  LogStateMutation("replace-cancelled-runtime-candidate", correlation, "READY", before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::READY, transitionGeneration};
}

bool VideoOutputCoordinator::DiscardPreparedRuntimeCandidate(
    uint64_t transitionGeneration,
    std::optional<OutputResourceToken> runtimeOutputTargetToken) noexcept
{
  if (m_preparedActivation || !m_pending ||
      m_pending->transitionGeneration != transitionGeneration)
    return false;
  const bool ordinaryReady = m_pending->state == PendingOutputState::READY &&
                             !m_pending->destructiveActivation;
  const bool destroyedSurfaceReady =
      m_pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED &&
      m_pending->destructiveActivation &&
      m_pending->destructiveActivation->previousSurface &&
      *m_pending->destructiveActivation->previousSurface != PreviousSurfaceDisposition::PRESERVED;
  if (!ordinaryReady && !destroyedSurfaceReady)
    return false;
  const auto& preparedTarget = m_pending->preparedResources.runtimeOutputTarget;
  if ((runtimeOutputTargetToken && !runtimeOutputTargetToken->IsValid()) ||
      (preparedTarget &&
       (preparedTarget->HasToken() != runtimeOutputTargetToken.has_value() ||
        (runtimeOutputTargetToken &&
         preparedTarget->token->generation != runtimeOutputTargetToken->generation))) ||
      (!preparedTarget && runtimeOutputTargetToken))
    return false;

  // The candidate never became ACTIVE, so this is cancellation of an unpublished lease rather
  // than retirement of an installed owner. Resource token generations remain consumed forever.
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_pending->preparedResources = {};
  if (ordinaryReady)
    m_pending->state = PendingOutputState::REQUESTED;
  LogStateMutation("discard-prepared-runtime-candidate", correlation, "DISCARDED", before,
                   SnapshotState(m_active, m_pending));
  return true;
}

OutputCoordinatorResult VideoOutputCoordinator::BeginDestructiveActivation(
    uint64_t transitionGeneration)
{
  return BeginDestructiveActivationInternal(transitionGeneration, 0);
}

OutputCoordinatorResult VideoOutputCoordinator::BeginDestructiveActivation(
    const PhysicalActivationPlan& plan)
{
  if (!plan.destructiveActivationRequired || !IsPhysicalActivationPlanCurrent(plan))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            plan.correlation.transitionGeneration};
  return BeginDestructiveActivationInternal(plan.correlation.transitionGeneration,
                                            plan.generation);
}

OutputCoordinatorResult VideoOutputCoordinator::BeginDestructiveActivationInternal(
    uint64_t transitionGeneration, uint64_t physicalActivationPlanGeneration)
{
  if ((m_physicalActivationPlan &&
       (!physicalActivationPlanGeneration ||
        m_physicalActivationPlan->generation != physicalActivationPlanGeneration)) ||
      (physicalActivationPlanGeneration &&
       (!m_physicalActivationPlan ||
        m_physicalActivationPlan->generation != physicalActivationPlanGeneration)))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  if (m_preparedActivation)
    return {OutputCoordinatorResultCode::ACTIVATION_RESERVED, transitionGeneration};
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (m_pending->state != PendingOutputState::READY)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  const bool surfaceChanges =
      !m_active || !HasSamePhysicalOutputSurfaceContract(m_active->contracts.surface,
                                                         m_pending->contracts.surface);
  if (!surfaceChanges)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  const auto attemptGeneration = AllocateActivationAttemptGeneration();
  if (!attemptGeneration)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED, transitionGeneration};
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_pending->destructiveActivation = DestructiveActivationAttempt{
      *attemptGeneration, std::nullopt, std::nullopt, physicalActivationPlanGeneration};
  m_pending->state = PendingOutputState::ACTIVATING;
  LogStateMutation("begin-destructive-activation", correlation, "ACTIVATING", before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED,
          transitionGeneration,
          std::nullopt,
          std::nullopt,
          OutputTransitionFailure::NONE,
          *attemptGeneration};
}

bool VideoOutputCoordinator::AbortDestructiveActivationBeforeDisposition(
    uint64_t transitionGeneration, uint64_t activationAttemptGeneration) noexcept
{
  if (m_preparedActivation || !m_pending ||
      m_pending->transitionGeneration != transitionGeneration ||
      m_pending->state != PendingOutputState::ACTIVATING ||
      !m_pending->destructiveActivation ||
      m_pending->destructiveActivation->generation != activationAttemptGeneration ||
      m_pending->destructiveActivation->previousSurface)
    return false;

  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_pending->destructiveActivation.reset();
  m_pending->state = PendingOutputState::READY;
  LogStateMutation("abort-destructive-activation", correlation, "READY", before,
                   SnapshotState(m_active, m_pending));
  return true;
}

OutputCoordinatorResult VideoOutputCoordinator::RecordPreviousSurfaceDisposition(
    uint64_t transitionGeneration,
    uint64_t activationAttemptGeneration,
    PreviousSurfaceDisposition disposition)
{
  return RecordPreviousSurfaceDispositionInternal(transitionGeneration,
                                                  activationAttemptGeneration, disposition, 0);
}

OutputCoordinatorResult VideoOutputCoordinator::RecordPreviousSurfaceDisposition(
    const PhysicalActivationPlan& plan,
    uint64_t activationAttemptGeneration,
    PreviousSurfaceDisposition disposition)
{
  // PRESERVED is a truthful terminal failure of a destructive plan: it records that the
  // predecessor survived and never permits reservation derivation. Other mismatches are stale.
  if (!plan.destructiveActivationRequired ||
      (disposition != plan.expectedDisposition &&
       disposition != PreviousSurfaceDisposition::PRESERVED) ||
      !IsPhysicalActivationPlanCurrent(plan))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            plan.correlation.transitionGeneration};
  const auto result = RecordPreviousSurfaceDispositionInternal(
      plan.correlation.transitionGeneration, activationAttemptGeneration, disposition,
      plan.generation);
  if (result.code == OutputCoordinatorResultCode::PREVIOUS_SURFACE_PRESERVED)
    m_physicalActivationPlan.reset();
  return result;
}

OutputCoordinatorResult VideoOutputCoordinator::RecordPreviousSurfaceDispositionInternal(
    uint64_t transitionGeneration,
    uint64_t activationAttemptGeneration,
    PreviousSurfaceDisposition disposition,
    uint64_t physicalActivationPlanGeneration)
{
  if ((m_physicalActivationPlan &&
       (!physicalActivationPlanGeneration ||
        m_physicalActivationPlan->generation != physicalActivationPlanGeneration)) ||
      (physicalActivationPlanGeneration &&
       (!m_physicalActivationPlan ||
        m_physicalActivationPlan->generation != physicalActivationPlanGeneration)))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  if (m_preparedActivation)
    return {OutputCoordinatorResultCode::ACTIVATION_RESERVED, transitionGeneration};
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration ||
      !m_pending->destructiveActivation ||
      m_pending->destructiveActivation->generation != activationAttemptGeneration ||
      m_pending->destructiveActivation->physicalActivationPlanGeneration !=
          physicalActivationPlanGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (m_pending->state != PendingOutputState::ACTIVATING ||
      (m_active && disposition == PreviousSurfaceDisposition::NOT_PRESENT) ||
      (!m_active && disposition != PreviousSurfaceDisposition::NOT_PRESENT))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};

  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_pending->destructiveActivation->previousSurface = disposition;
  if (disposition == PreviousSurfaceDisposition::PRESERVED)
  {
    m_pending->state = PendingOutputState::ACTIVATION_FAILED_PRESERVED;
    LogStateMutation("record-previous-surface", correlation, "PRESERVED", before,
                     SnapshotState(m_active, m_pending));
    return {OutputCoordinatorResultCode::PREVIOUS_SURFACE_PRESERVED,
            transitionGeneration,
            m_active ? std::optional<uint64_t>{m_active->outputGeneration} : std::nullopt,
            std::nullopt,
            OutputTransitionFailure::NONE,
            activationAttemptGeneration};
  }

  if (m_active)
  {
    m_pending->destructiveActivation->terminalPreviousSurfaceToken = m_active->resources.surface;
    m_active->resources.surface.reset();
    m_active->physicalAvailability =
        ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED;
  }
  m_pending->state = PendingOutputState::PREVIOUS_SURFACE_DESTROYED;
  LogStateMutation("record-previous-surface", correlation, "DESTROYED", before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED,
          transitionGeneration,
          std::nullopt,
          std::nullopt,
          OutputTransitionFailure::NONE,
          activationAttemptGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::Activate(
    uint64_t transitionGeneration,
    std::optional<OutputResourceToken> surfaceToken,
    std::optional<uint64_t> activationAttemptGeneration)
{
  OutputCoordinatorActivationTicket ticket;
  auto result = PrepareActivation(transitionGeneration, surfaceToken,
                                  activationAttemptGeneration, ticket);
  if (result.code != OutputCoordinatorResultCode::ACTIVATION_PREPARED)
    return result;
  CommitActivation(ticket);
  result.code = OutputCoordinatorResultCode::ACTIVATED;
  return result;
}

OutputCoordinatorResult VideoOutputCoordinator::PrepareActivation(
    uint64_t transitionGeneration,
    std::optional<OutputResourceToken> surfaceToken,
    std::optional<uint64_t> activationAttemptGeneration,
    OutputCoordinatorActivationTicket& ticket)
{
  return PrepareActivationInternal(transitionGeneration, surfaceToken,
                                   activationAttemptGeneration, 0, ticket);
}

OutputCoordinatorResult VideoOutputCoordinator::PrepareActivation(
    const PhysicalActivationPlan& plan,
    std::optional<OutputResourceToken> surfaceToken,
    std::optional<uint64_t> activationAttemptGeneration,
    OutputCoordinatorActivationTicket& ticket)
{
  ticket = {};
  if (!IsPhysicalActivationPlanCurrent(plan) ||
      (plan.destructiveActivationRequired &&
       (!m_pending || m_pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED)) ||
      (!plan.destructiveActivationRequired &&
       (!m_pending || m_pending->state != PendingOutputState::READY)))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            plan.correlation.transitionGeneration};
  const auto result = PrepareActivationInternal(plan.correlation.transitionGeneration,
                                                surfaceToken, activationAttemptGeneration,
                                                plan.generation, ticket);
  if (result.code == OutputCoordinatorResultCode::ACTIVATION_PREPARED)
    m_physicalActivationPlan.reset(); // The exact one-shot plan is now sealed into the ticket.
  return result;
}

OutputCoordinatorResult VideoOutputCoordinator::PrepareActivationInternal(
    uint64_t transitionGeneration,
    std::optional<OutputResourceToken> surfaceToken,
    std::optional<uint64_t> activationAttemptGeneration,
    uint64_t physicalActivationPlanGeneration,
    OutputCoordinatorActivationTicket& ticket)
{
  ticket = {};
  if ((m_physicalActivationPlan &&
       (!physicalActivationPlanGeneration ||
        m_physicalActivationPlan->generation != physicalActivationPlanGeneration)) ||
      (physicalActivationPlanGeneration &&
       (!m_physicalActivationPlan ||
        m_physicalActivationPlan->generation != physicalActivationPlanGeneration)))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  if (m_preparedActivation)
    return {OutputCoordinatorResultCode::ACTIVATION_RESERVED, transitionGeneration};
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (m_pending->destructiveActivation &&
      m_pending->destructiveActivation->physicalActivationPlanGeneration !=
          physicalActivationPlanGeneration)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  const VideoOutputContractChangePlan changes =
      m_active ? ClassifyVideoOutputContractChange(m_active->contracts, m_pending->contracts)
               : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                               OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                               OutputContractAction::REBUILD_RENDER_TARGET,
                                               OutputContractAction::UPDATE_GUI_COMPOSITE};
  const bool surfaceChanges = changes.surface == OutputContractAction::TRANSITION_SURFACE;
  if ((surfaceChanges && (m_pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED ||
                          !surfaceToken || !surfaceToken->IsValid())) ||
      (!surfaceChanges && (m_pending->state != PendingOutputState::READY || surfaceToken ||
                           activationAttemptGeneration)) ||
      (surfaceChanges &&
       (!activationAttemptGeneration || !m_pending->destructiveActivation ||
        m_pending->destructiveActivation->generation != *activationAttemptGeneration)))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  OutputResourceTokens nextResources = m_pending->preparedResources;
  OutputResourceTokens replacedResources;
  if (m_active)
  {
    const auto transferSurface = [](OutputContractAction action,
                                    const std::optional<OutputResourceToken>& activeToken,
                                    std::optional<OutputResourceToken>& nextToken,
                                    std::optional<OutputResourceToken>& retiredToken)
    {
      if (action == OutputContractAction::NONE)
        nextToken = activeToken;
      else
        retiredToken = activeToken;
    };
    const auto transferResource = [](OutputContractAction action,
                                     const OutputResourceRequirement& activeResource,
                                     OutputResourceRequirement& nextResource,
                                     OutputResourceRequirement& retiredResource)
    {
      if (action == OutputContractAction::NONE &&
          nextResource.state == OutputResourceRequirementState::REQUIRED_NOT_READY)
        nextResource = activeResource;
      else if (activeResource.state == OutputResourceRequirementState::READY)
        retiredResource = activeResource;
    };
    transferSurface(changes.surface, m_active->resources.surface, nextResources.surface,
                    replacedResources.surface);
    transferResource(changes.metadata, m_active->resources.metadata, nextResources.metadata,
                     replacedResources.metadata);
    transferResource(changes.target, m_active->resources.target, nextResources.target,
                     replacedResources.target);
    transferResource(changes.gui, m_active->resources.gui, nextResources.gui,
                     replacedResources.gui);

    // Runtime output graphs/pools are physical owners of one immutable runtime generation. Their
    // replacement is independent of semantic target-contract equality. An absent candidate
    // binding means this transition does not replace that owner; explicit NOT_REQUIRED retires
    // it without fabricating a successor token.
    if (nextResources.runtimeOutputTarget)
    {
      if (m_active->resources.runtimeOutputTarget &&
          m_active->resources.runtimeOutputTarget->state ==
              OutputResourceRequirementState::READY)
        replacedResources.runtimeOutputTarget =
            m_active->resources.runtimeOutputTarget;
    }
    else
      nextResources.runtimeOutputTarget = m_active->resources.runtimeOutputTarget;
  }
  if (surfaceChanges)
    nextResources.surface = surfaceToken;

  if (surfaceChanges && m_pending->destructiveActivation &&
      SameToken(nextResources.surface,
                m_pending->destructiveActivation->terminalPreviousSurfaceToken))
    return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP, transitionGeneration};

  if (surfaceChanges && m_active)
    replacedResources.surface.reset();

  const auto duplicatesReplaced = [&](const std::optional<OutputResourceToken>& next,
                                      const std::optional<OutputResourceToken>& replaced)
  { return SameToken(next, replaced); };
  if (duplicatesReplaced(Token(nextResources, OutputResourceKind::SURFACE),
                         Token(replacedResources, OutputResourceKind::SURFACE)) ||
      duplicatesReplaced(Token(nextResources, OutputResourceKind::METADATA),
                         Token(replacedResources, OutputResourceKind::METADATA)) ||
      duplicatesReplaced(Token(nextResources, OutputResourceKind::RENDER_TARGET),
                         Token(replacedResources, OutputResourceKind::RENDER_TARGET)) ||
      duplicatesReplaced(Token(nextResources, OutputResourceKind::RUNTIME_OUTPUT_TARGET),
                         Token(replacedResources, OutputResourceKind::RUNTIME_OUTPUT_TARGET)) ||
      duplicatesReplaced(Token(nextResources, OutputResourceKind::GUI_COMPOSITE),
                         Token(replacedResources, OutputResourceKind::GUI_COMPOSITE)))
    return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP, transitionGeneration};

  const auto tokenIsRetiring =
      [this](OutputResourceKind kind, const std::optional<OutputResourceToken>& token)
  {
    if (!token)
      return false;
    return std::any_of(m_retiring.begin(), m_retiring.end(),
                       [&](const auto& record)
                       {
                         const RetiringOutputResource* resource = nullptr;
                         switch (kind)
                         {
                           case OutputResourceKind::SURFACE:
                             resource = &record.surface;
                             break;
                           case OutputResourceKind::METADATA:
                             resource = &record.metadata;
                             break;
                           case OutputResourceKind::RENDER_TARGET:
                             resource = &record.target;
                             break;
                           case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
                             resource = &record.runtimeOutputTarget;
                             break;
                           case OutputResourceKind::GUI_COMPOSITE:
                             resource = &record.gui;
                             break;
                         }
                         return resource && SameToken(token, resource->token);
                       });
  };
  if (tokenIsRetiring(OutputResourceKind::SURFACE,
                      Token(nextResources, OutputResourceKind::SURFACE)) ||
      tokenIsRetiring(OutputResourceKind::METADATA,
                      Token(nextResources, OutputResourceKind::METADATA)) ||
      tokenIsRetiring(OutputResourceKind::RENDER_TARGET,
                      Token(nextResources, OutputResourceKind::RENDER_TARGET)) ||
      tokenIsRetiring(OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                      Token(nextResources, OutputResourceKind::RUNTIME_OUTPUT_TARGET)) ||
      tokenIsRetiring(OutputResourceKind::GUI_COMPOSITE,
                      Token(nextResources, OutputResourceKind::GUI_COMPOSITE)))
    return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP, transitionGeneration};

  const auto outputGeneration = AllocateOutputGeneration();
  if (!outputGeneration)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED, transitionGeneration};

  const auto ownerIdentity = AllocateActiveOwnerIdentity();
  if (!ownerIdentity)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED, transitionGeneration};

  std::optional<RetiringOutputRecord> retiring;
  const bool hasReplacedResources = Token(replacedResources, OutputResourceKind::SURFACE) ||
                                    Token(replacedResources, OutputResourceKind::METADATA) ||
                                    Token(replacedResources, OutputResourceKind::RENDER_TARGET) ||
                                    Token(replacedResources,
                                          OutputResourceKind::RUNTIME_OUTPUT_TARGET) ||
                                    Token(replacedResources, OutputResourceKind::GUI_COMPOSITE);
  if (m_active && hasReplacedResources)
  {
    try
    {
      m_retiring.reserve(m_retiring.size() + 1);
    }
    catch (...)
    {
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
    }
    retiring = RetiringOutputRecord{
        0,
        m_active->outputGeneration,
        m_active->targetUse,
        RetiringOutputState::PENDING,
        MakeRetiringResource(replacedResources.surface),
        MakeRetiringResource(replacedResources.metadata.token),
        MakeRetiringResource(replacedResources.target.token),
        MakeRetiringResource(replacedResources.runtimeOutputTarget
                                 ? replacedResources.runtimeOutputTarget->token
                                 : std::nullopt),
        MakeRetiringResource(replacedResources.gui.token),
        m_active->ownerIdentity};
  }

  const auto nextTicket = NextOutputCoordinatorGeneration(m_activationTicketGeneration);
  if (!nextTicket)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED, transitionGeneration};
  ticket = {*nextTicket, transitionGeneration, *outputGeneration, activationAttemptGeneration,
            surfaceToken, *ownerIdentity, physicalActivationPlanGeneration};
  m_activationTicketGeneration = *nextTicket;
  ActiveOutputRecord nextActive{*outputGeneration, transitionGeneration,
                                m_pending->authorization.targetUse, m_pending->authorization,
                                m_pending->contracts, nextResources,
                                ActiveOutputRecord::PhysicalAvailability::DRAWABLE, *ownerIdentity,
                                OutputTransitionCorrelation{m_coordinatorLifetimeIdentity,
                                                            transitionGeneration}};
  m_preparedActivation.emplace(PreparedActivation{ticket, std::move(nextActive),
                                                  std::move(retiring)});
  return {OutputCoordinatorResultCode::ACTIVATION_PREPARED,
          transitionGeneration,
          *outputGeneration,
          std::nullopt,
          OutputTransitionFailure::NONE,
          activationAttemptGeneration};
}

bool VideoOutputCoordinator::IsActivationTicketCurrent(
    OutputCoordinatorActivationTicket ticket) const noexcept
{
  return ticket.IsValid() && m_preparedActivation && m_preparedActivation->ticket == ticket;
}

void VideoOutputCoordinator::CommitActivation(OutputCoordinatorActivationTicket ticket) noexcept
{
  assert(IsActivationTicketCurrent(ticket));
  if (!IsActivationTicketCurrent(ticket))
    return;

  CommitActivationAfterValidation();
}

void VideoOutputCoordinator::CommitActivationAfterValidation() noexcept
{
  static_assert(std::is_nothrow_move_constructible_v<RetiringOutputRecord>);
  static_assert(std::is_nothrow_move_constructible_v<ActiveOutputRecord>);
  static_assert(std::is_nothrow_move_assignable_v<std::optional<ActiveOutputRecord>>);

  auto prepared = std::move(*m_preparedActivation);
  m_preparedActivation.reset();
  if (prepared.retiring)
    m_retiring.push_back(std::move(*prepared.retiring));
  m_active = std::move(prepared.active);
  m_pending.reset();
}

void VideoOutputCoordinator::CancelActivation(OutputCoordinatorActivationTicket ticket) noexcept
{
  if (IsActivationTicketCurrent(ticket))
    m_preparedActivation.reset();
}

std::optional<OutputCoordinatorActivationAbandonmentTicket>
VideoOutputCoordinator::PrepareActivationAbandonment(
    OutputCoordinatorActivationTicket activation,
    OutputTransitionCorrelation correlation) const noexcept
{
  if (!correlation.IsValid() || !IsActivationTicketCurrent(activation) || !m_pending ||
      Correlate(m_pending->transitionGeneration) != correlation)
    return std::nullopt;

  if (m_pending->state == PendingOutputState::READY && !m_pending->destructiveActivation &&
      !activation.activationAttemptGeneration && !activation.surfaceToken &&
      activation.physicalActivationPlanGeneration != 0 && m_active && m_active->IsDrawable() &&
      m_active->resources.surface && m_active->resources.surface->IsValid() &&
      HasSamePhysicalOutputSurfaceContract(m_active->contracts.surface,
                                          m_pending->contracts.surface))
    return OutputCoordinatorActivationAbandonmentTicket{
        correlation, activation, {}, m_pending->preparedResources,
        m_active->ownerIdentity, m_active->resources.surface};

  if (m_pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED ||
      !m_pending->destructiveActivation ||
      m_pending->destructiveActivation->generation == 0 ||
      m_pending->destructiveActivation->previousSurface != PreviousSurfaceDisposition::DESTROYED ||
      activation.physicalActivationPlanGeneration == 0 ||
      m_pending->destructiveActivation->physicalActivationPlanGeneration !=
          activation.physicalActivationPlanGeneration ||
      !m_pending->destructiveActivation->terminalPreviousSurfaceToken ||
      (m_active &&
       (m_active->physicalAvailability !=
            ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED ||
        m_active->resources.surface)))
    return std::nullopt;

  return OutputCoordinatorActivationAbandonmentTicket{
      correlation, activation, *m_pending->destructiveActivation, m_pending->preparedResources,
      {}, std::nullopt};
}

bool VideoOutputCoordinator::IsActivationAbandonmentCurrent(
    const OutputCoordinatorActivationAbandonmentTicket& ticket) const noexcept
{
  if (!ticket.IsValid() || !IsActivationTicketCurrent(ticket.activation) || !m_pending ||
      Correlate(m_pending->transitionGeneration) != ticket.correlation ||
      m_pending->preparedResources.surface != ticket.preparedResources.surface ||
      m_pending->preparedResources.metadata.state != ticket.preparedResources.metadata.state ||
      m_pending->preparedResources.metadata.token != ticket.preparedResources.metadata.token ||
      m_pending->preparedResources.target.state != ticket.preparedResources.target.state ||
      m_pending->preparedResources.target.token != ticket.preparedResources.target.token ||
      m_pending->preparedResources.gui.state != ticket.preparedResources.gui.state ||
      m_pending->preparedResources.gui.token != ticket.preparedResources.gui.token ||
      m_pending->preparedResources.runtimeOutputTarget.has_value() !=
          ticket.preparedResources.runtimeOutputTarget.has_value())
    return false;

  if (ticket.preparedResources.runtimeOutputTarget &&
      (m_pending->preparedResources.runtimeOutputTarget->state !=
           ticket.preparedResources.runtimeOutputTarget->state ||
       m_pending->preparedResources.runtimeOutputTarget->token !=
           ticket.preparedResources.runtimeOutputTarget->token))
    return false;

  if (ticket.preservedOwner.IsValid())
    return m_pending->state == PendingOutputState::READY && !m_pending->destructiveActivation &&
           m_active && m_active->IsDrawable() && m_active->ownerIdentity == ticket.preservedOwner &&
           m_active->resources.surface == ticket.preservedSurface &&
           HasSamePhysicalOutputSurfaceContract(m_active->contracts.surface,
                                               m_pending->contracts.surface);

  return m_pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED &&
         m_pending->destructiveActivation &&
         m_pending->destructiveActivation->generation == ticket.destructive.generation &&
         m_pending->destructiveActivation->previousSurface == ticket.destructive.previousSurface &&
         m_pending->destructiveActivation->terminalPreviousSurfaceToken ==
             ticket.destructive.terminalPreviousSurfaceToken &&
         m_pending->destructiveActivation->physicalActivationPlanGeneration ==
             ticket.destructive.physicalActivationPlanGeneration &&
         (!m_active ||
          (m_active->physicalAvailability ==
               ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED &&
           !m_active->resources.surface));
}

void VideoOutputCoordinator::CommitActivationAbandonmentAfterValidation(
    const OutputCoordinatorActivationAbandonmentTicket& ticket) noexcept
{
  assert(IsActivationAbandonmentCurrent(ticket));
  // All candidate bindings are withdrawn by the enclosing transition-service transaction. Keep
  // the pending request and its destructive disposition so replacement must use the explicit
  // destroyed-predecessor recovery lane rather than pretending the predecessor is reusable.
  m_preparedActivation.reset();
  m_pending->preparedResources = {};
  // Same-surface abandonment consumes candidate preparation but does not retire
  // or reopen the physical predecessor. A new request must prepare fresh resources.
  if (ticket.preservedOwner.IsValid())
    m_pending->state = PendingOutputState::REQUESTED;
}

OutputCoordinatorResult VideoOutputCoordinator::FailPending(uint64_t transitionGeneration,
                                                            OutputTransitionFailure failure)
{
  if (m_preparedActivation)
    return {OutputCoordinatorResultCode::ACTIVATION_RESERVED, transitionGeneration};
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (m_pending->state != PendingOutputState::REQUESTED &&
      m_pending->state != PendingOutputState::READY)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  if (failure == OutputTransitionFailure::NONE ||
      failure == OutputTransitionFailure::DESTRUCTIVE_ACTIVATION_FAILED ||
      failure == OutputTransitionFailure::RESTORATION_FAILED ||
      failure == OutputTransitionFailure::CANCELLED)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_preparedActivation.reset();
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_pending.reset();
  LogStateMutation("fail-pending", correlation, "FAILED_PRESERVED_ACTIVE", before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::FAILED_PRESERVED_ACTIVE, transitionGeneration,
          m_active ? std::optional<uint64_t>{m_active->outputGeneration} : std::nullopt,
          std::nullopt, failure};
}

OutputCoordinatorResult VideoOutputCoordinator::FailDestructiveActivation(
    uint64_t transitionGeneration,
    uint64_t activationAttemptGeneration,
    OutputTransitionFailure failure)
{
  if (m_preparedActivation)
    return {OutputCoordinatorResultCode::ACTIVATION_RESERVED, transitionGeneration};
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration ||
      !m_pending->destructiveActivation ||
      m_pending->destructiveActivation->generation != activationAttemptGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (m_pending->state != PendingOutputState::ACTIVATION_FAILED_PRESERVED ||
      failure != OutputTransitionFailure::DESTRUCTIVE_ACTIVATION_FAILED)
  {
    if (m_active || m_pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED ||
        failure != OutputTransitionFailure::DESTRUCTIVE_ACTIVATION_FAILED)
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
    const auto before = SnapshotState(m_active, m_pending);
    const auto correlation = Correlate(transitionGeneration);
    m_preparedActivation.reset();
    RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
    m_pending.reset();
    LogStateMutation("fail-destructive-activation", correlation,
                     "ACTIVATION_FAILED_INACTIVE", before,
                     SnapshotState(m_active, m_pending));
    return {OutputCoordinatorResultCode::ACTIVATION_FAILED_INACTIVE,
            transitionGeneration,
            std::nullopt,
            std::nullopt,
            failure,
            activationAttemptGeneration};
  }
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_preparedActivation.reset();
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_pending.reset();
  LogStateMutation("fail-destructive-activation", correlation, "FAILED_PRESERVED_ACTIVE",
                   before, SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::FAILED_PRESERVED_ACTIVE,
          transitionGeneration,
          m_active ? std::optional<uint64_t>{m_active->outputGeneration} : std::nullopt,
          std::nullopt,
          failure,
          activationAttemptGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::RestoreActive(
    uint64_t transitionGeneration,
    uint64_t activationAttemptGeneration,
    OutputResourceToken restoredSurfaceToken)
{
  if (m_preparedActivation)
    return {OutputCoordinatorResultCode::ACTIVATION_RESERVED, transitionGeneration};
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration ||
      !m_pending->destructiveActivation ||
      m_pending->destructiveActivation->generation != activationAttemptGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (!m_active || m_pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED ||
      !restoredSurfaceToken.IsValid() ||
      SameToken(std::optional<OutputResourceToken>{restoredSurfaceToken},
                m_pending->destructiveActivation->terminalPreviousSurfaceToken))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  const bool tokenIsRetiring =
      std::any_of(m_retiring.begin(), m_retiring.end(),
                  [&](const auto& record)
                  {
                    return SameToken(std::optional<OutputResourceToken>{restoredSurfaceToken},
                                     record.surface.token);
                  });
  if (tokenIsRetiring)
    return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP, transitionGeneration};

  const auto outputGeneration = AllocateOutputGeneration();
  if (!outputGeneration)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED,
            transitionGeneration,
            std::nullopt,
            std::nullopt,
            OutputTransitionFailure::NONE,
            activationAttemptGeneration};

  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  m_preparedActivation.reset();
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_active->resources.surface = restoredSurfaceToken;
  m_active->physicalAvailability = ActiveOutputRecord::PhysicalAvailability::DRAWABLE;
  m_active->outputGeneration = *outputGeneration;
  m_pending.reset();
  LogStateMutation("restore-active", correlation, "RESTORED_ACTIVE", before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::RESTORED_ACTIVE,
          transitionGeneration,
          *outputGeneration,
          std::nullopt,
          OutputTransitionFailure::NONE,
          activationAttemptGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::FailRestoration(
    uint64_t transitionGeneration, uint64_t activationAttemptGeneration)
{
  if (m_preparedActivation)
    return {OutputCoordinatorResultCode::ACTIVATION_RESERVED, transitionGeneration};
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration ||
      !m_pending->destructiveActivation ||
      m_pending->destructiveActivation->generation != activationAttemptGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (!m_active || m_pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED ||
      m_active->IsDrawable())
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  m_preparedActivation.reset();
  const auto before = SnapshotState(m_active, m_pending);
  const auto correlation = Correlate(transitionGeneration);
  OutputResourceTokens survivingActiveResources = m_active->resources;
  survivingActiveResources.surface.reset();
  RetireResources(m_active->transitionGeneration, survivingActiveResources,
                  m_active->outputGeneration, m_active->targetUse,
                  m_active->ownerIdentity);
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_active.reset();
  m_pending.reset();
  LogStateMutation("fail-restoration", correlation, "RESTORATION_FAILED_INACTIVE", before,
                   SnapshotState(m_active, m_pending));
  return {OutputCoordinatorResultCode::RESTORATION_FAILED_INACTIVE,
          transitionGeneration,
          std::nullopt,
          std::nullopt,
          OutputTransitionFailure::RESTORATION_FAILED,
          activationAttemptGeneration};
}

bool VideoOutputCoordinator::HasDuplicateResourceOwnership() const
{
  constexpr OutputResourceKind kinds[]{OutputResourceKind::SURFACE, OutputResourceKind::METADATA,
                                       OutputResourceKind::RENDER_TARGET,
                                       OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                       OutputResourceKind::GUI_COMPOSITE};
  for (const auto kind : kinds)
  {
    std::vector<uint64_t> generations;
    const auto add = [&generations](const std::optional<OutputResourceToken>& token)
    {
      if (token)
        generations.push_back(token->generation);
    };
    if (m_active)
      add(Token(m_active->resources, kind));
    if (m_pending)
      add(Token(m_pending->preparedResources, kind));
    for (const auto& record : m_retiring)
      add(Resource(record, kind).token);
    std::sort(generations.begin(), generations.end());
    if (std::adjacent_find(generations.begin(), generations.end()) != generations.end())
      return true;
  }
  return false;
}

OutputCoordinatorResult VideoOutputCoordinator::CompleteRetiringResource(
    uint64_t retirementGeneration,
    OutputResourceKind kind,
    uint64_t resourceGeneration,
    OutputResourceCompletion completion)
{
  const auto it =
      std::find_if(m_retiring.begin(), m_retiring.end(), [retirementGeneration](const auto& record)
                   { return record.retirementGeneration == retirementGeneration; });
  if (it == m_retiring.end())
    return {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION};
  RetiringOutputResource* resource = Resource(*it, kind);
  if (!resource || !resource->token || resource->token->generation != resourceGeneration ||
      resource->state != OutputResourceRetirementState::PENDING)
    return {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION};
  resource->state = completion == OutputResourceCompletion::TERMINAL_SUCCESS
                        ? OutputResourceRetirementState::COMPLETE
                        : OutputResourceRetirementState::FAILED;
  if (completion == OutputResourceCompletion::TERMINAL_FAILURE)
  {
    it->state = RetiringOutputState::FAILED;
    return {OutputCoordinatorResultCode::RETIREMENT_UPDATED};
  }
  if (it->IsTerminallyComplete())
  {
    m_retiring.erase(it);
    return {OutputCoordinatorResultCode::RETIREMENT_COMPLETE};
  }
  return {OutputCoordinatorResultCode::RETIREMENT_UPDATED};
}

OutputCoordinatorResult VideoOutputCoordinator::CompleteRetiringResource(
    OutputActiveOwnerIdentity ownerIdentity,
    OutputResourceKind kind,
    uint64_t resourceGeneration,
    OutputResourceCompletion completion)
{
  if (!ownerIdentity.IsValid() || resourceGeneration == 0)
    return {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION};
  const auto it = std::find_if(m_retiring.begin(), m_retiring.end(), [ownerIdentity](const auto& record)
  { return record.ownerIdentity == ownerIdentity; });
  if (it == m_retiring.end())
    return {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION};
  RetiringOutputResource* resource = Resource(*it, kind);
  if (!resource || !resource->token || resource->token->generation != resourceGeneration ||
      resource->state != OutputResourceRetirementState::PENDING)
    return {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION};
  resource->state = completion == OutputResourceCompletion::TERMINAL_SUCCESS
                        ? OutputResourceRetirementState::COMPLETE
                        : OutputResourceRetirementState::FAILED;
  if (completion == OutputResourceCompletion::TERMINAL_FAILURE)
  {
    it->state = RetiringOutputState::FAILED;
    return {OutputCoordinatorResultCode::RETIREMENT_UPDATED};
  }
  if (it->IsTerminallyComplete())
  {
    m_retiring.erase(it);
    return {OutputCoordinatorResultCode::RETIREMENT_COMPLETE};
  }
  return {OutputCoordinatorResultCode::RETIREMENT_UPDATED};
}

} // namespace KODI::VIDEO
