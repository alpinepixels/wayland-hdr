/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoOutputCoordinator.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace KODI::VIDEO
{
namespace
{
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
  if (contracts.surface.channelDepth == 0 || contracts.target.width == 0 ||
      contracts.target.height == 0 || contracts.target.executionContextGeneration == 0 ||
      !std::isfinite(contracts.gui.sdrReferenceWhiteNits) ||
      contracts.gui.sdrReferenceWhiteNits <= 0.0F ||
      !ValidOptionalNonNegative(contracts.target.minimumLuminanceNits) ||
      !ValidOptionalNonNegative(contracts.target.peakLuminanceNits) ||
      !contracts.metadata.staticMetadata.IsStructurallyValid())
    return false;

  const auto orderedLuminance =
      [](const std::optional<float>& minimum, const std::optional<float>& peak)
  { return !minimum || !peak || *minimum <= *peak; };
  if (!orderedLuminance(contracts.target.minimumLuminanceNits,
                        contracts.target.peakLuminanceNits) ||
      contracts.surface.range != contracts.metadata.range ||
      contracts.surface.range != contracts.target.range ||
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
        return contracts.target.encoding == OutputEncoding::SDR_BT709 &&
               contracts.metadata.primaries == OutputColorPrimaries::BT709 &&
               contracts.target.primaries == OutputColorPrimaries::BT709 &&
               contracts.target.transfer == OutputColorTransfer::SDR &&
               contracts.gui.encoding == GuiCompositeEncoding::SDR_DIRECT &&
               !contracts.metadata.staticMetadata.masteringDisplay &&
               !contracts.metadata.staticMetadata.contentLight &&
               !contracts.target.minimumLuminanceNits && !contracts.target.peakLuminanceNits &&
               contracts.target.luminanceSource == HdrOutputLuminanceSource::NONE;
      case OutputSurfaceEncoding::PQ:
        return contracts.target.encoding == OutputEncoding::PQ_BT2020 &&
               contracts.metadata.primaries == OutputColorPrimaries::BT2020 &&
               contracts.target.primaries == OutputColorPrimaries::BT2020 &&
               contracts.target.transfer == OutputColorTransfer::PQ &&
               contracts.gui.encoding == GuiCompositeEncoding::SDR_IN_PQ &&
               contracts.target.peakLuminanceNits && *contracts.target.peakLuminanceNits > 0.0F &&
               contracts.target.luminanceSource != HdrOutputLuminanceSource::NONE;
      case OutputSurfaceEncoding::HLG:
        return contracts.target.encoding == OutputEncoding::HLG_BT2020 &&
               contracts.metadata.primaries == OutputColorPrimaries::BT2020 &&
               contracts.target.primaries == OutputColorPrimaries::BT2020 &&
               contracts.target.transfer == OutputColorTransfer::HLG &&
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
  return left.owner == right.owner && left.identity.epoch == right.identity.epoch &&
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

const std::optional<OutputResourceToken>& Token(const OutputResourceTokens& resources,
                                                OutputResourceKind kind)
{
  switch (kind)
  {
    case OutputResourceKind::SURFACE:
      return resources.surface;
    case OutputResourceKind::METADATA:
      return resources.metadata;
    case OutputResourceKind::RENDER_TARGET:
      return resources.target;
    case OutputResourceKind::GUI_COMPOSITE:
      return resources.gui;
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
    case OutputResourceKind::GUI_COMPOSITE:
      return &record.gui;
  }
  return nullptr;
}
} // namespace

bool OutputPresentationAuthorization::IsValid() const
{
  if (rendererGeneration == 0 || displayGeneration == 0 || settingsGeneration == 0)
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
         HasSameVideoRenderTargetContract(left.target, right.target) &&
         HasSameGuiCompositeContract(left.gui, right.gui);
}

VideoOutputContractChangePlan ClassifyVideoOutputContractChange(
    const VideoOutputContracts& active, const VideoOutputContracts& requested)
{
  return {HasSamePhysicalOutputSurfaceContract(active.surface, requested.surface)
              ? OutputContractAction::NONE
              : OutputContractAction::TRANSITION_SURFACE,
          HasSameOutputImageDescriptionContract(active.metadata, requested.metadata)
              ? OutputContractAction::NONE
              : OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
          HasSameVideoRenderTargetContract(active.target, requested.target)
              ? OutputContractAction::NONE
              : OutputContractAction::REBUILD_RENDER_TARGET,
          HasSameGuiCompositeContract(active.gui, requested.gui)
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
  return complete(surface) && complete(metadata) && complete(target) && complete(gui);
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

void VideoOutputCoordinator::RetireResources(uint64_t retirementGeneration,
                                             const OutputResourceTokens& resources,
                                             std::optional<uint64_t> outputGeneration,
                                             std::optional<PresentationTargetUseCorrelation> targetUse)
{
  if (!resources.surface && !resources.metadata && !resources.target && !resources.gui)
    return;
  m_retiring.push_back(
      {retirementGeneration, outputGeneration, targetUse, RetiringOutputState::PENDING,
       MakeRetiringResource(resources.surface), MakeRetiringResource(resources.metadata),
       MakeRetiringResource(resources.target), MakeRetiringResource(resources.gui)});
}

PresentationTargetRetirementEvidenceState
VideoOutputCoordinator::ObservePresentationTargetOutputRetirement(
    const PresentationTargetUseCorrelation& target) const
{
  if (!target.IsValid())
    return PresentationTargetRetirementEvidenceState::UNKNOWN;

  if (m_active && m_active->authorization.targetUse == target)
    return m_active->resources.target && m_active->resources.target->IsValid()
               ? PresentationTargetRetirementEvidenceState::OUTSTANDING
               : PresentationTargetRetirementEvidenceState::UNKNOWN;

  if (m_pending && m_pending->authorization.targetUse == target)
    return m_pending->preparedResources.target && m_pending->preparedResources.target->IsValid()
               ? PresentationTargetRetirementEvidenceState::OUTSTANDING
               : PresentationTargetRetirementEvidenceState::UNKNOWN;

  bool found{false};
  for (const auto& record : m_retiring)
  {
    if (!record.targetUse || *record.targetUse != target)
      continue;
    found = true;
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
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_pending.reset();
}

OutputCoordinatorResult VideoOutputCoordinator::Request(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputContracts& contracts,
    uint64_t deadline)
{
  if (!authorization.IsValid())
    return {OutputCoordinatorResultCode::INVALID_AUTHORIZATION};
  if (!ValidContracts(contracts))
    return {OutputCoordinatorResultCode::INVALID_CONTRACT};

  if (authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL &&
      (contracts.surface.encoding != OutputSurfaceEncoding::SDR ||
       contracts.metadata.encoding != OutputSurfaceEncoding::SDR ||
       contracts.target.encoding != OutputEncoding::SDR_BT709 ||
       contracts.gui.encoding != GuiCompositeEncoding::SDR_DIRECT))
    return {OutputCoordinatorResultCode::INVALID_AUTHORIZATION};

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

  if (m_active && HasSameVideoOutputContracts(m_active->contracts, contracts))
  {
    std::optional<uint64_t> cancelled;
    if (m_pending)
    {
      cancelled = m_pending->transitionGeneration;
      CancelPendingForReplacement();
    }
    m_active->authorization = authorization;
    return {cancelled ? OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING
                      : OutputCoordinatorResultCode::REBOUND_ACTIVE,
            m_active->transitionGeneration, m_active->outputGeneration, cancelled};
  }

  std::optional<uint64_t> cancelled;
  if (m_pending)
  {
    if (SameAuthorization(m_pending->authorization, authorization) &&
        HasSameVideoOutputContracts(m_pending->contracts, contracts))
      return {OutputCoordinatorResultCode::REQUESTED, m_pending->transitionGeneration};
    cancelled = m_pending->transitionGeneration;
  }

  const auto generation = AllocateTransitionGeneration();
  if (!generation)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED};
  PendingOutputRecord replacement{
      *generation, PendingOutputState::REQUESTED, authorization, contracts, {}, std::nullopt,
      deadline};
  if (m_pending)
    CancelPendingForReplacement();
  m_pending = std::move(replacement);
  return {cancelled ? OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING
                    : OutputCoordinatorResultCode::REQUESTED,
          *generation, std::nullopt, cancelled};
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
  const auto validForChange =
      [](const std::optional<OutputResourceToken>& token, OutputContractAction action)
  { return action == OutputContractAction::NONE ? !token : token && token->IsValid(); };
  if (!validForChange(prerequisites.metadata, changes.metadata) ||
      !validForChange(prerequisites.target, changes.target) ||
      !validForChange(prerequisites.gui, changes.gui))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};

  constexpr OutputResourceKind kinds[]{OutputResourceKind::METADATA,
                                       OutputResourceKind::RENDER_TARGET,
                                       OutputResourceKind::GUI_COMPOSITE};
  for (const auto kind : kinds)
  {
    const auto& prepared = Token(prerequisites, kind);
    if ((m_active && SameToken(prepared, Token(m_active->resources, kind))) ||
        std::any_of(m_retiring.begin(), m_retiring.end(), [&](const auto& record)
                    { return SameToken(prepared, Resource(record, kind).token); }))
      return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP, transitionGeneration};
  }
  m_pending->preparedResources = prerequisites;
  m_pending->state = PendingOutputState::READY;
  return {OutputCoordinatorResultCode::READY, transitionGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::BeginDestructiveActivation(
    uint64_t transitionGeneration)
{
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
  m_pending->destructiveActivation =
      DestructiveActivationAttempt{*attemptGeneration, std::nullopt, std::nullopt};
  m_pending->state = PendingOutputState::ACTIVATING;
  return {OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED,
          transitionGeneration,
          std::nullopt,
          std::nullopt,
          OutputTransitionFailure::NONE,
          *attemptGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::RecordPreviousSurfaceDisposition(
    uint64_t transitionGeneration,
    uint64_t activationAttemptGeneration,
    PreviousSurfaceDisposition disposition)
{
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration ||
      !m_pending->destructiveActivation ||
      m_pending->destructiveActivation->generation != activationAttemptGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (m_pending->state != PendingOutputState::ACTIVATING ||
      (m_active && disposition == PreviousSurfaceDisposition::NOT_PRESENT) ||
      (!m_active && disposition != PreviousSurfaceDisposition::NOT_PRESENT))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};

  m_pending->destructiveActivation->previousSurface = disposition;
  if (disposition == PreviousSurfaceDisposition::PRESERVED)
  {
    m_pending->state = PendingOutputState::ACTIVATION_FAILED_PRESERVED;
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
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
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
    const auto transfer = [](OutputContractAction action,
                             const std::optional<OutputResourceToken>& activeToken,
                             std::optional<OutputResourceToken>& nextToken,
                             std::optional<OutputResourceToken>& retiredToken)
    {
      if (action == OutputContractAction::NONE)
        nextToken = activeToken;
      else
        retiredToken = activeToken;
    };
    transfer(changes.surface, m_active->resources.surface, nextResources.surface,
             replacedResources.surface);
    transfer(changes.metadata, m_active->resources.metadata, nextResources.metadata,
             replacedResources.metadata);
    transfer(changes.target, m_active->resources.target, nextResources.target,
             replacedResources.target);
    transfer(changes.gui, m_active->resources.gui, nextResources.gui, replacedResources.gui);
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
  if (duplicatesReplaced(nextResources.surface, replacedResources.surface) ||
      duplicatesReplaced(nextResources.metadata, replacedResources.metadata) ||
      duplicatesReplaced(nextResources.target, replacedResources.target) ||
      duplicatesReplaced(nextResources.gui, replacedResources.gui))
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
                           case OutputResourceKind::GUI_COMPOSITE:
                             resource = &record.gui;
                             break;
                         }
                         return resource && SameToken(token, resource->token);
                       });
  };
  if (tokenIsRetiring(OutputResourceKind::SURFACE, nextResources.surface) ||
      tokenIsRetiring(OutputResourceKind::METADATA, nextResources.metadata) ||
      tokenIsRetiring(OutputResourceKind::RENDER_TARGET, nextResources.target) ||
      tokenIsRetiring(OutputResourceKind::GUI_COMPOSITE, nextResources.gui))
    return {OutputCoordinatorResultCode::DUPLICATE_RESOURCE_OWNERSHIP, transitionGeneration};

  const auto outputGeneration = AllocateOutputGeneration();
  if (!outputGeneration)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED, transitionGeneration};

  if (m_active)
    RetireResources(m_active->transitionGeneration, replacedResources, m_active->outputGeneration,
                    m_active->authorization.targetUse);
  m_active = ActiveOutputRecord{*outputGeneration, transitionGeneration, m_pending->authorization,
                                m_pending->contracts, nextResources};
  m_pending.reset();
  return {OutputCoordinatorResultCode::ACTIVATED,
          transitionGeneration,
          *outputGeneration,
          std::nullopt,
          OutputTransitionFailure::NONE,
          activationAttemptGeneration};
}

OutputCoordinatorResult VideoOutputCoordinator::FailPending(uint64_t transitionGeneration,
                                                            OutputTransitionFailure failure)
{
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
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_pending.reset();
  return {OutputCoordinatorResultCode::FAILED_PRESERVED_ACTIVE, transitionGeneration,
          m_active ? std::optional<uint64_t>{m_active->outputGeneration} : std::nullopt,
          std::nullopt, failure};
}

OutputCoordinatorResult VideoOutputCoordinator::FailDestructiveActivation(
    uint64_t transitionGeneration,
    uint64_t activationAttemptGeneration,
    OutputTransitionFailure failure)
{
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
    RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
    m_pending.reset();
    return {OutputCoordinatorResultCode::ACTIVATION_FAILED_INACTIVE,
            transitionGeneration,
            std::nullopt,
            std::nullopt,
            failure,
            activationAttemptGeneration};
  }
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_pending.reset();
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

  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_active->resources.surface = restoredSurfaceToken;
  m_active->physicalAvailability = ActiveOutputRecord::PhysicalAvailability::DRAWABLE;
  m_active->outputGeneration = *outputGeneration;
  m_pending.reset();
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
  if (!m_pending)
    return {OutputCoordinatorResultCode::NO_PENDING_TRANSITION};
  if (m_pending->transitionGeneration != transitionGeneration ||
      !m_pending->destructiveActivation ||
      m_pending->destructiveActivation->generation != activationAttemptGeneration)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, transitionGeneration};
  if (!m_active || m_pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED ||
      m_active->IsDrawable())
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES, transitionGeneration};
  OutputResourceTokens survivingActiveResources = m_active->resources;
  survivingActiveResources.surface.reset();
  RetireResources(m_active->transitionGeneration, survivingActiveResources,
                  m_active->outputGeneration, m_active->authorization.targetUse);
  RetireResources(m_pending->transitionGeneration, m_pending->preparedResources, std::nullopt);
  m_active.reset();
  m_pending.reset();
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

} // namespace KODI::VIDEO
