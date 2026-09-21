/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoOutputShadow.h"

#include <algorithm>
#include <cassert>
#include <limits>

namespace KODI::VIDEO
{
namespace
{
uint64_t AdvanceOrInvalidate(uint64_t value)
{
  return value == std::numeric_limits<uint64_t>::max() ? 0 : value + 1;
}
} // namespace

CurrentOutputMailboxResult CurrentOutputAuthorizationMailbox::Publish(
    CurrentOutputAuthorizationCommand command)
{
  const uint64_t generation = AdvanceOrInvalidate(m_mailboxGeneration);
  if (generation == 0 || m_qualificationGeneration == 0)
    return CurrentOutputMailboxResult::GENERATION_EXHAUSTED;

  command.mailboxGeneration = generation;
  command.qualificationGeneration = m_qualificationGeneration;
  if (m_activationDeferral)
  {
    try
    {
      m_activationDeferredEvents.push_back(
          {CurrentOutputMailboxEventType::COMMAND, command.qualificationGeneration, command, true});
    }
    catch (...)
    {
      return CurrentOutputMailboxResult::ALLOCATION_FAILED;
    }
  }
  else
    m_latestCommand = std::move(command);

  m_mailboxGeneration = generation;
  if (m_activationDeferral)
  {
    // The command is retained in the ordered deferred queue. Keep a latest-command snapshot for
    // publisher-side exact correlation checks without making it another drainable event.
    m_latestCommand = std::move(command);
  }
  return m_activationDeferral ? CurrentOutputMailboxResult::DEFERRED
                              : CurrentOutputMailboxResult::PUBLISHED;
}

CurrentOutputMailboxResult CurrentOutputAuthorizationMailbox::Invalidate()
{
  const uint64_t generation = AdvanceOrInvalidate(m_qualificationGeneration);
  if (generation == 0)
    return CurrentOutputMailboxResult::GENERATION_EXHAUSTED;

  if (m_activationDeferral)
  {
    try
    {
      m_activationDeferredEvents.push_back(
          {CurrentOutputMailboxEventType::INVALIDATION, generation, std::nullopt});
    }
    catch (...)
    {
      return CurrentOutputMailboxResult::ALLOCATION_FAILED;
    }
  }
  m_qualificationGeneration = generation;
  m_latestCommand.reset();
  if (!m_activationDeferral)
    m_pendingInvalidation = generation;
  return m_activationDeferral ? CurrentOutputMailboxResult::DEFERRED
                              : CurrentOutputMailboxResult::INVALIDATED;
}

std::optional<CurrentOutputAuthorizationCommand>
CurrentOutputAuthorizationMailbox::LatestCommand() const
{
  return m_latestCommand;
}

std::optional<CurrentOutputMailboxEvent> CurrentOutputAuthorizationMailbox::Peek() const
{
  if (!m_activationDeferredEvents.empty())
    return m_activationDeferredEvents.front();
  if (m_pendingInvalidation)
  {
    return CurrentOutputMailboxEvent{CurrentOutputMailboxEventType::INVALIDATION,
                                     *m_pendingInvalidation, std::nullopt};
  }
  if (!m_latestCommand)
    return std::nullopt;

  return CurrentOutputMailboxEvent{CurrentOutputMailboxEventType::COMMAND,
                                   m_latestCommand->qualificationGeneration, m_latestCommand};
}

bool CurrentOutputAuthorizationMailbox::Consume(const CurrentOutputMailboxEvent& event)
{
  if (m_activationDeferral)
    return false;
  if (!Matches(event))
    return false;

  if (!m_activationDeferredEvents.empty())
  {
    if (event.type == CurrentOutputMailboxEventType::COMMAND && m_latestCommand && event.command &&
        m_latestCommand->mailboxGeneration == event.command->mailboxGeneration)
      m_latestCommand.reset();
    m_activationDeferredEvents.pop_front();
    return true;
  }

  if (event.type == CurrentOutputMailboxEventType::INVALIDATION)
  {
    m_pendingInvalidation.reset();
    return true;
  }

  m_latestCommand.reset();
  return true;
}

bool CurrentOutputAuthorizationMailbox::Matches(const CurrentOutputMailboxEvent& event) const
{
  if (!m_activationDeferredEvents.empty())
  {
    const auto& front = m_activationDeferredEvents.front();
    if (front.type != event.type || front.qualificationGeneration != event.qualificationGeneration)
      return false;
    if (front.type == CurrentOutputMailboxEventType::INVALIDATION)
      return !event.requiresPlatformHandoff;
    return front.command && event.command &&
           front.command->mailboxGeneration == event.command->mailboxGeneration &&
           front.requiresPlatformHandoff == event.requiresPlatformHandoff;
  }
  if (event.type == CurrentOutputMailboxEventType::INVALIDATION)
    return m_pendingInvalidation && *m_pendingInvalidation == event.qualificationGeneration;

  return event.command && m_latestCommand &&
         event.command->mailboxGeneration == m_latestCommand->mailboxGeneration &&
         event.qualificationGeneration == m_latestCommand->qualificationGeneration;
}

std::optional<CurrentOutputMailboxEvent> CurrentOutputAuthorizationMailbox::Take()
{
  if (m_activationDeferral)
    return std::nullopt;
  const auto event = Peek();
  if (event)
    static_cast<void>(Consume(*event));
  return event;
}

bool CurrentOutputAuthorizationMailbox::BeginActivationDeferral(
    OutputTransitionCorrelation correlation)
{
  if (!correlation.IsValid() || m_activationDeferral || m_pendingInvalidation || m_latestCommand ||
      !m_activationDeferredEvents.empty())
    return false;
  m_activationDeferral = correlation;
  return true;
}

bool CurrentOutputAuthorizationMailbox::EndActivationDeferral(
    OutputTransitionCorrelation correlation) noexcept
{
  if (!m_activationDeferral || *m_activationDeferral != correlation)
    return false;
  m_activationDeferral.reset();
  return true;
}

uint64_t VideoOutputShadowObserver::NextObservationGeneration()
{
  m_observationGeneration = AdvanceOrInvalidate(m_observationGeneration);
  return m_observationGeneration;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::ReportMetadataOwnerReady(
    OutputTransitionCorrelation correlation,
    std::optional<uint64_t> preparedResourceGeneration)
{
  return ReportOwnerReady(correlation, OutputResourceKind::METADATA,
                          preparedResourceGeneration);
}

OutputOwnerBindingStatus VideoOutputShadowObserver::ReportGuiOwnerReady(
    OutputTransitionCorrelation correlation,
    std::optional<GuiCompositeResourceIdentity> resource)
{
  if (resource && !resource->IsValid())
    return OutputOwnerBindingStatus::INVALID;
  return ReportOwnerReady(correlation, OutputResourceKind::GUI_COMPOSITE,
                          resource ? std::optional<uint64_t>{resource->generation} : std::nullopt);
}

OutputOwnerBindingStatus VideoOutputShadowObserver::RegisterRuntimeOutputOwnersCandidate(
    OutputTransitionCorrelation correlation,
    OutputOwnerInstanceIdentity ownerIdentity)
{
  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || !ownerIdentity.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return OutputOwnerBindingStatus::INVALID;

  const auto changes = m_coordinator.GetActive()
                           ? ClassifyVideoOutputContractChange(m_coordinator.GetActive()->contracts,
                                                               pending->contracts)
                           : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                                           OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                                           OutputContractAction::REBUILD_RENDER_TARGET,
                                                           OutputContractAction::UPDATE_GUI_COMPOSITE};
  const bool surfaceRequired = changes.surface != OutputContractAction::NONE;
  const bool targetRequired = changes.target != OutputContractAction::NONE;
  if (!surfaceRequired && !targetRequired)
    return OutputOwnerBindingStatus::NOT_REQUIRED;

  const auto* surfaceBinding = surfaceRequired
                                   ? FindOwnerBinding(correlation, OutputResourceKind::SURFACE,
                                                      OutputOwnerBindingLifecycle::PREPARED)
                                   : nullptr;
  const auto* targetBinding = targetRequired
                                  ? FindOwnerBinding(correlation, OutputResourceKind::RENDER_TARGET,
                                                     OutputOwnerBindingLifecycle::PREPARED)
                                  : nullptr;
  if (surfaceBinding || targetBinding)
  {
    if ((!surfaceRequired || (surfaceBinding &&
                              surfaceBinding->ownerInstanceIdentity == ownerIdentity)) &&
        (!targetRequired || (targetBinding &&
                             targetBinding->ownerInstanceIdentity == ownerIdentity)))
      return OutputOwnerBindingStatus::DUPLICATE;
    return OutputOwnerBindingStatus::CONFLICT;
  }
  const bool requestable = pending->state == PendingOutputState::REQUESTED;
  const bool retryAfterSurfaceDisposition =
      pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED &&
      pending->destructiveActivation && pending->destructiveActivation->previousSurface &&
      *pending->destructiveActivation->previousSurface != PreviousSurfaceDisposition::PRESERVED;
  if (!requestable && !retryAfterSurfaceDisposition)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  std::optional<OutputResourceToken> surfaceToken;
  std::optional<OutputResourceToken> targetToken;
  if (surfaceRequired)
  {
    surfaceToken = m_coordinator.AllocateResourceToken();
    if (!surfaceToken)
      return OutputOwnerBindingStatus::TOKEN_EXHAUSTED;
  }
  if (targetRequired)
  {
    targetToken = m_coordinator.AllocateResourceToken();
    if (!targetToken)
      return OutputOwnerBindingStatus::TOKEN_EXHAUSTED;
  }
  if (surfaceToken)
    m_ownerBindings.push_back({correlation, OutputResourceKind::SURFACE,
                               OutputResourceRequirement::Ready(*surfaceToken), std::nullopt,
                               ownerIdentity, OutputOwnerBindingLifecycle::PREPARED});
  if (targetToken)
    m_ownerBindings.push_back({correlation, OutputResourceKind::RENDER_TARGET,
                               OutputResourceRequirement::Ready(*targetToken), std::nullopt,
                               ownerIdentity, OutputOwnerBindingLifecycle::PREPARED});
  if (surfaceToken || targetToken)
    BumpOwnerBindingRevision();
  // The native owner is concrete and retained by this staged candidate now; host/runtime
  // authority publication is deliberately not part of resource readiness.
  const auto readiness = TryMarkCoordinatorReady();
  if (readiness == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET ||
      readiness == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE)
    return readiness;
  return readiness;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::CancelRuntimeOutputOwnersCandidate(
    OutputTransitionCorrelation correlation,
    OutputOwnerInstanceIdentity ownerIdentity) noexcept
{
  if (!correlation.IsValid() || !ownerIdentity.IsValid())
    return OutputOwnerBindingStatus::INVALID;
  bool found{false};
  std::optional<OutputResourceToken> targetToken;
  for (const auto& binding : m_ownerBindings)
  {
    if (binding.correlation != correlation ||
        (binding.kind != OutputResourceKind::SURFACE &&
         binding.kind != OutputResourceKind::RENDER_TARGET) ||
        binding.ownerInstanceIdentity != ownerIdentity ||
        binding.lifecycle != OutputOwnerBindingLifecycle::PREPARED)
      continue;
    found = true;
    if (binding.kind == OutputResourceKind::RENDER_TARGET && binding.requirement.HasToken())
      targetToken = binding.requirement.token;
  }
  if (!found)
    return OutputOwnerBindingStatus::NOT_REQUIRED;

  const auto& pending = m_coordinator.GetPending();
  if (!pending || m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  if ((pending->state == PendingOutputState::READY ||
       pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED) &&
      !m_coordinator.DiscardPreparedRuntimeCandidate(correlation.transitionGeneration, targetToken))
    return OutputOwnerBindingStatus::INVALID;
  if (pending->state != PendingOutputState::READY &&
      pending->state != PendingOutputState::REQUESTED &&
      pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED)
    return OutputOwnerBindingStatus::INVALID;

  bool changed{false};
  for (auto& binding : m_ownerBindings)
  {
    if (binding.correlation != correlation ||
        (binding.kind != OutputResourceKind::SURFACE &&
         binding.kind != OutputResourceKind::RENDER_TARGET) ||
        binding.ownerInstanceIdentity != ownerIdentity ||
        binding.lifecycle != OutputOwnerBindingLifecycle::PREPARED)
      continue;
    binding.lifecycle = OutputOwnerBindingLifecycle::TERMINAL;
    changed = true;
  }
  if (changed)
    BumpOwnerBindingRevision();
  return OutputOwnerBindingStatus::BOUND;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::ReportOwnerReady(
    OutputTransitionCorrelation correlation,
    OutputResourceKind kind,
    std::optional<uint64_t> ownerResourceGeneration,
    std::optional<OutputOwnerInstanceIdentity> ownerInstanceIdentity)
{
  if ((kind != OutputResourceKind::METADATA && kind != OutputResourceKind::GUI_COMPOSITE &&
       kind != OutputResourceKind::RENDER_TARGET && kind != OutputResourceKind::SURFACE) ||
      (ownerInstanceIdentity && !ownerInstanceIdentity->IsValid()))
    return OutputOwnerBindingStatus::INVALID;
  if (ownerResourceGeneration && *ownerResourceGeneration == 0)
    return OutputOwnerBindingStatus::INVALID;

  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  const auto changes = m_coordinator.GetActive()
                          ? ClassifyVideoOutputContractChange(m_coordinator.GetActive()->contracts,
                                                              pending->contracts)
                          : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                                          OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                                          OutputContractAction::REBUILD_RENDER_TARGET,
                                                          OutputContractAction::UPDATE_GUI_COMPOSITE};
  OutputContractAction action{OutputContractAction::NONE};
  switch (kind)
  {
    case OutputResourceKind::SURFACE: action = changes.surface; break;
    case OutputResourceKind::METADATA: action = changes.metadata; break;
    case OutputResourceKind::RENDER_TARGET: action = changes.target; break;
    case OutputResourceKind::GUI_COMPOSITE: action = changes.gui; break;
  }
  if (action == OutputContractAction::NONE)
    return OutputOwnerBindingStatus::NOT_REQUIRED;

  if (const auto* existing = FindOwnerBinding(correlation, kind,
                                               OutputOwnerBindingLifecycle::PENDING))
  {
    if (existing->ownerResourceGeneration != ownerResourceGeneration ||
        existing->ownerInstanceIdentity != ownerInstanceIdentity)
      return OutputOwnerBindingStatus::CONFLICT;
    return existing->requirement.state == OutputResourceRequirementState::NOT_REQUIRED
               ? OutputOwnerBindingStatus::NOT_REQUIRED
               : OutputOwnerBindingStatus::DUPLICATE;
  }
  if (const auto* existing = FindOwnerBinding(correlation, kind,
                                               OutputOwnerBindingLifecycle::ACTIVE))
  {
    if (existing->ownerResourceGeneration == ownerResourceGeneration &&
        existing->ownerInstanceIdentity == ownerInstanceIdentity)
      return OutputOwnerBindingStatus::DUPLICATE;
    return OutputOwnerBindingStatus::CONFLICT;
  }
  if (pending->state != PendingOutputState::REQUESTED)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  if (kind == OutputResourceKind::METADATA || kind == OutputResourceKind::GUI_COMPOSITE)
  {
    if (!m_currentCommand || !m_currentCommand->preparation)
      return OutputOwnerBindingStatus::INVALID;
    const auto& preparation = *m_currentCommand->preparation;
    if (kind == OutputResourceKind::METADATA)
    {
      const bool noResource =
          preparation.metadata.kind == OutputMetadataPreparationKind::NATIVE_SDR &&
          preparation.metadata.preparedResourceGeneration == 0 && !ownerResourceGeneration;
      const bool exactResource =
          preparation.metadata.kind == OutputMetadataPreparationKind::PREPARED_RESOURCE &&
          preparation.metadata.preparedResourceGeneration != 0 && ownerResourceGeneration &&
          *ownerResourceGeneration == preparation.metadata.preparedResourceGeneration;
      if (!noResource && !exactResource)
        return OutputOwnerBindingStatus::INVALID;
    }
    else
    {
      const bool noResource =
          preparation.gui.encoding == GuiCompositeEncoding::SDR_DIRECT &&
          preparation.gui.preparedResourceGeneration == 0 && !ownerResourceGeneration;
      const bool exactResource = preparation.gui.preparedResourceGeneration != 0 &&
                                 ownerResourceGeneration &&
                                 *ownerResourceGeneration ==
                                     preparation.gui.preparedResourceGeneration;
      if (!noResource && !exactResource)
        return OutputOwnerBindingStatus::INVALID;
    }
  }
  else if (!ownerInstanceIdentity)
  {
    // Persistent native resources must identify their concrete candidate owner; metadata and
    // GUI preparation generations are deliberately not accepted as these identities.
    return OutputOwnerBindingStatus::INVALID;
  }

  OutputResourceRequirement requirement;
  if (!ownerResourceGeneration)
  {
    requirement = OutputResourceRequirement::NotRequired();
  }
  else
  {
    auto token = m_coordinator.AllocateResourceToken();
    if (!token)
      return OutputOwnerBindingStatus::TOKEN_EXHAUSTED;
    requirement = OutputResourceRequirement::Ready(*token);
  }

  m_ownerBindings.push_back({correlation, kind, requirement, ownerResourceGeneration,
                             ownerInstanceIdentity,
                             requirement.state == OutputResourceRequirementState::NOT_REQUIRED
                                 ? OutputOwnerBindingLifecycle::TERMINAL
                                 : OutputOwnerBindingLifecycle::PENDING});
  BumpOwnerBindingRevision();

  // Surface identity is recorded independently and is never passed through MarkReady().
  const auto readiness = TryMarkCoordinatorReady();
  if (readiness == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET ||
      readiness == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE)
    return readiness;
  if (readiness == OutputOwnerBindingStatus::INVALID ||
      readiness == OutputOwnerBindingStatus::TOKEN_EXHAUSTED ||
      readiness == OutputOwnerBindingStatus::STALE_TRANSITION)
    return readiness;
  return ownerResourceGeneration ? OutputOwnerBindingStatus::BOUND
                                 : OutputOwnerBindingStatus::NOT_REQUIRED;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::TryMarkCoordinatorReady()
{
  const auto& pending = m_coordinator.GetPending();
  const bool replacingCancelledCandidate =
      pending && pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED &&
      pending->destructiveActivation && pending->destructiveActivation->generation != 0;
  if (!pending || (pending->state != PendingOutputState::REQUESTED &&
                   pending->state != PendingOutputState::READY &&
                   !replacingCancelledCandidate))
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  const auto changes = m_coordinator.GetActive()
                           ? ClassifyVideoOutputContractChange(m_coordinator.GetActive()->contracts,
                                                               pending->contracts)
                           : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                                           OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                                           OutputContractAction::REBUILD_RENDER_TARGET,
                                                           OutputContractAction::UPDATE_GUI_COMPOSITE};
  OutputResourceTokens resources;
  const auto applyBinding = [&](OutputContractAction action, OutputResourceKind kind,
                                OutputResourceRequirement& requirement)
  {
    if (action == OutputContractAction::NONE)
      return OutputOwnerBindingStatus::BOUND;
    const auto correlation = m_coordinator.Correlate(pending->transitionGeneration);
    const auto* binding = correlation
                              ? FindOwnerBinding(*correlation, kind,
                                                 kind == OutputResourceKind::SURFACE ||
                                                         kind == OutputResourceKind::RENDER_TARGET
                                                     ? OutputOwnerBindingLifecycle::PREPARED
                                                     : OutputOwnerBindingLifecycle::PENDING)
                              : nullptr;
    if (!binding && correlation)
      binding = FindOwnerBinding(*correlation, kind, OutputOwnerBindingLifecycle::TERMINAL);
    if (!binding)
      return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
    requirement = binding->requirement;
    if (requirement.state == OutputResourceRequirementState::REQUIRED_NOT_READY)
      return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
    return OutputOwnerBindingStatus::BOUND;
  };

  const auto correlation = m_coordinator.Correlate(pending->transitionGeneration);
  if (!correlation)
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  if (applyBinding(changes.metadata, OutputResourceKind::METADATA, resources.metadata) !=
          OutputOwnerBindingStatus::BOUND ||
      applyBinding(changes.gui, OutputResourceKind::GUI_COMPOSITE, resources.gui) !=
          OutputOwnerBindingStatus::BOUND)
    return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
  if (applyBinding(changes.target, OutputResourceKind::RENDER_TARGET, resources.target) !=
      OutputOwnerBindingStatus::BOUND)
    return changes.target == OutputContractAction::NONE
               ? OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE
               : OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET;
  if (changes.surface != OutputContractAction::NONE)
  {
    const auto* surface = FindOwnerBinding(*correlation, OutputResourceKind::SURFACE,
                                           OutputOwnerBindingLifecycle::PREPARED);
    if (!surface)
      return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
  }

  if (pending->state == PendingOutputState::READY)
    return OutputOwnerBindingStatus::BOUND;

  if (pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED &&
      pending->destructiveActivation &&
      pending->destructiveActivation->generation != 0)
  {
    const auto result = m_coordinator.ReplaceCancelledRuntimeCandidate(
        pending->transitionGeneration,
        pending->destructiveActivation->generation, resources);
    return result.code == OutputCoordinatorResultCode::READY ? OutputOwnerBindingStatus::BOUND
                                                            : OutputOwnerBindingStatus::INVALID;
  }

  const auto result = m_coordinator.MarkReady(pending->transitionGeneration, resources);
  return result.code == OutputCoordinatorResultCode::READY ? OutputOwnerBindingStatus::BOUND
                                                          : OutputOwnerBindingStatus::INVALID;
}

const OutputOwnerResourceBinding* VideoOutputShadowObserver::FindOwnerBinding(
    OutputResourceKind kind) const noexcept
{
  const auto it = std::find_if(m_ownerBindings.rbegin(), m_ownerBindings.rend(),
                               [kind](const auto& binding) { return binding.kind == kind; });
  return it == m_ownerBindings.rend() ? nullptr : &*it;
}

const OutputOwnerResourceBinding* VideoOutputShadowObserver::FindOwnerBinding(
    OutputTransitionCorrelation correlation,
    OutputResourceKind kind,
    OutputOwnerBindingLifecycle lifecycle) const noexcept
{
  const auto it = std::find_if(m_ownerBindings.rbegin(), m_ownerBindings.rend(),
                               [correlation, kind, lifecycle](const auto& binding)
                               {
                                 return binding.correlation == correlation &&
                                        binding.kind == kind && binding.lifecycle == lifecycle;
                               });
  return it == m_ownerBindings.rend() ? nullptr : &*it;
}

std::vector<OutputOwnerResourceBinding> VideoOutputShadowObserver::OwnerBindingsFor(
    OutputTransitionCorrelation correlation) const
{
  std::vector<OutputOwnerResourceBinding> bindings;
  if (!correlation.IsValid())
    return bindings;
  for (const auto& binding : m_ownerBindings)
  {
    if (binding.correlation == correlation)
      bindings.emplace_back(binding);
  }
  return bindings;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::MarkOwnerBindingsActive(
    OutputTransitionCorrelation correlation)
{
  const auto& active = m_coordinator.GetActive();
  if (!correlation.IsValid() || !active ||
      m_coordinator.Correlate(active->transitionGeneration) != correlation)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  std::vector<size_t> retire;
  std::vector<size_t> terminalize;
  std::vector<size_t> activate;
  bool foundRequired{false};
  try
  {
  for (const auto& record : m_coordinator.GetRetiring())
  {
    for (size_t i = 0; i < m_ownerBindings.size(); ++i)
    {
      const auto& binding = m_ownerBindings[i];
      if (binding.correlation.transitionGeneration != record.retirementGeneration ||
          binding.lifecycle != OutputOwnerBindingLifecycle::ACTIVE ||
          !binding.requirement.HasToken())
        continue;
      const RetiringOutputResource* resource = nullptr;
      switch (binding.kind)
      {
        case OutputResourceKind::SURFACE: resource = &record.surface; break;
        case OutputResourceKind::METADATA: resource = &record.metadata; break;
        case OutputResourceKind::RENDER_TARGET: resource = &record.target; break;
        case OutputResourceKind::GUI_COMPOSITE: resource = &record.gui; break;
      }
      if (resource && resource->token &&
          resource->token->generation == binding.requirement.token->generation &&
          resource->state == OutputResourceRetirementState::PENDING)
        retire.push_back(i);
    }
  }

  for (size_t i = 0; i < m_ownerBindings.size(); ++i)
  {
    const auto& binding = m_ownerBindings[i];
    if (binding.correlation != correlation ||
        (binding.lifecycle != OutputOwnerBindingLifecycle::PENDING &&
         binding.lifecycle != OutputOwnerBindingLifecycle::PREPARED))
      continue;
    foundRequired = true;
    const auto& requirement = binding.requirement;
    if (requirement.state == OutputResourceRequirementState::NOT_REQUIRED)
    {
      terminalize.push_back(i);
      continue;
    }
    if (!requirement.HasToken())
      return OutputOwnerBindingStatus::INVALID;

    const std::optional<OutputResourceToken>* activeToken = nullptr;
    switch (binding.kind)
    {
      case OutputResourceKind::SURFACE: activeToken = &active->resources.surface; break;
      case OutputResourceKind::METADATA:
        if (active->resources.metadata.HasToken())
          activeToken = &active->resources.metadata.token;
        break;
      case OutputResourceKind::RENDER_TARGET:
        if (active->resources.target.HasToken())
          activeToken = &active->resources.target.token;
        break;
      case OutputResourceKind::GUI_COMPOSITE:
        if (active->resources.gui.HasToken())
          activeToken = &active->resources.gui.token;
        break;
    }
    if (!activeToken || !*activeToken ||
        (*activeToken)->generation != requirement.token->generation)
      return OutputOwnerBindingStatus::INVALID;
    activate.push_back(i);
  }
  }
  catch (...)
  {
    return OutputOwnerBindingStatus::INVALID;
  }

  for (const size_t index : retire)
    m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::RETIRING;
  for (const size_t index : terminalize)
    m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::TERMINAL;
  for (const size_t index : activate)
    m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::ACTIVE;
  if (!retire.empty() || !terminalize.empty() || !activate.empty())
    BumpOwnerBindingRevision();
  return foundRequired ? OutputOwnerBindingStatus::BOUND : OutputOwnerBindingStatus::DUPLICATE;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::PrepareOwnerBindingPromotion(
    OutputTransitionCorrelation correlation,
    OutputCoordinatorActivationTicket activation,
    OutputOwnerBindingPromotionTicket& ticket) const noexcept
{
  ticket = {};
  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || m_ownerBindingRevision == 0 || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation ||
      activation.transitionGeneration != correlation.transitionGeneration ||
      !m_coordinator.IsActivationTicketCurrent(activation))
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  const auto changes = m_coordinator.GetActive()
                           ? ClassifyVideoOutputContractChange(m_coordinator.GetActive()->contracts,
                                                               pending->contracts)
                           : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                                           OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                                           OutputContractAction::REBUILD_RENDER_TARGET,
                                                           OutputContractAction::UPDATE_GUI_COMPOSITE};
  const auto& active = m_coordinator.GetActive();
  if ((changes.surface == OutputContractAction::TRANSITION_SURFACE) !=
          activation.surfaceToken.has_value() ||
      (activation.surfaceToken && !activation.surfaceToken->IsValid()))
    return OutputOwnerBindingStatus::INVALID;

  OutputOwnerBindingPromotionTicket prepared;
  prepared.correlation = correlation;
  prepared.activation = activation;
  prepared.bindingRevision = m_ownerBindingRevision;

  const auto expectedRequirement = [&](OutputResourceKind kind)
      -> const OutputResourceRequirement* {
    switch (kind)
    {
      case OutputResourceKind::METADATA: return &pending->preparedResources.metadata;
      case OutputResourceKind::RENDER_TARGET: return &pending->preparedResources.target;
      case OutputResourceKind::GUI_COMPOSITE: return &pending->preparedResources.gui;
      case OutputResourceKind::SURFACE: return nullptr;
    }
    return nullptr;
  };
  const auto actionFor = [&](OutputResourceKind kind) {
    switch (kind)
    {
      case OutputResourceKind::SURFACE: return changes.surface;
      case OutputResourceKind::METADATA: return changes.metadata;
      case OutputResourceKind::RENDER_TARGET: return changes.target;
      case OutputResourceKind::GUI_COMPOSITE: return changes.gui;
    }
    return OutputContractAction::NONE;
  };
  const auto sameRequirement = [](const OutputResourceRequirement& left,
                                  const OutputResourceRequirement& right) {
    return left.state == right.state &&
           ((!left.token && !right.token) ||
            (left.token && right.token && left.token->generation == right.token->generation));
  };

  try
  {
    // Every changed candidate participant must be represented by the exact coordinator
    // requirement; no owner generation or token is inferred from another component.
    for (const auto kind : {OutputResourceKind::METADATA, OutputResourceKind::RENDER_TARGET,
                            OutputResourceKind::GUI_COMPOSITE})
    {
      if (actionFor(kind) == OutputContractAction::NONE)
        continue;
      const auto* expected = expectedRequirement(kind);
      if (!expected || expected->state == OutputResourceRequirementState::REQUIRED_NOT_READY)
        return kind == OutputResourceKind::RENDER_TARGET
                   ? OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET
                   : OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
      if (expected->state == OutputResourceRequirementState::READY && !expected->HasToken())
        return OutputOwnerBindingStatus::INVALID;
      if (expected->state == OutputResourceRequirementState::NOT_REQUIRED && expected->HasToken())
        return OutputOwnerBindingStatus::INVALID;

      size_t matching = 0;
      for (size_t i = 0; i < m_ownerBindings.size(); ++i)
      {
        const auto& binding = m_ownerBindings[i];
        if (binding.correlation != correlation || binding.kind != kind)
          continue;
        if (!sameRequirement(binding.requirement, *expected) &&
            binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL)
          return OutputOwnerBindingStatus::INVALID;
        if (!sameRequirement(binding.requirement, *expected))
          continue; // Terminal candidate attempts for this transition are historical only.
        if (expected->state == OutputResourceRequirementState::READY &&
            (binding.lifecycle == OutputOwnerBindingLifecycle::PENDING ||
             binding.lifecycle == OutputOwnerBindingLifecycle::PREPARED))
        {
          prepared.activate.push_back(i);
          ++matching;
        }
        else if (expected->state == OutputResourceRequirementState::NOT_REQUIRED &&
                 binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL)
          ++matching;
      }
      if (matching != 1)
        return OutputOwnerBindingStatus::INVALID;
    }

    if (changes.surface == OutputContractAction::TRANSITION_SURFACE)
    {
      size_t matching = 0;
      for (size_t i = 0; i < m_ownerBindings.size(); ++i)
      {
        const auto& binding = m_ownerBindings[i];
        if (binding.correlation != correlation || binding.kind != OutputResourceKind::SURFACE ||
            binding.lifecycle != OutputOwnerBindingLifecycle::PREPARED ||
            !binding.requirement.HasToken() ||
            binding.requirement.token->generation != activation.surfaceToken->generation)
          continue;
        prepared.activate.push_back(i);
        ++matching;
      }
      if (matching != 1)
        return OutputOwnerBindingStatus::INVALID;
    }

    // Build the complete old-owner retirement plan before changing any lifecycle. A successful
    // destructive surface disposition terminalizes the old surface binding immediately, before
    // this activation reservation is prepared. Other changed active tokens must still have one
    // exact ACTIVE binding that can be linked to the coordinator's new retirement record.
    if (active)
    {
      for (const auto kind : {OutputResourceKind::SURFACE, OutputResourceKind::METADATA,
                              OutputResourceKind::RENDER_TARGET,
                              OutputResourceKind::GUI_COMPOSITE})
      {
        if (actionFor(kind) == OutputContractAction::NONE)
          continue;
        std::optional<uint64_t> activeToken;
        switch (kind)
        {
          case OutputResourceKind::SURFACE:
            if (active->resources.surface)
              activeToken = active->resources.surface->generation;
            break;
          case OutputResourceKind::METADATA:
            if (active->resources.metadata.HasToken())
              activeToken = active->resources.metadata.token->generation;
            break;
          case OutputResourceKind::RENDER_TARGET:
            if (active->resources.target.HasToken())
              activeToken = active->resources.target.token->generation;
            break;
          case OutputResourceKind::GUI_COMPOSITE:
            if (active->resources.gui.HasToken())
              activeToken = active->resources.gui.token->generation;
            break;
        }
        if (kind == OutputResourceKind::SURFACE &&
            active->physicalAvailability ==
                ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED)
        {
          size_t matching = 0;
          for (size_t i = 0; i < m_ownerBindings.size(); ++i)
          {
            const auto& binding = m_ownerBindings[i];
            if (binding.correlation.transitionGeneration == active->transitionGeneration &&
                binding.kind == kind && binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL &&
                binding.requirement.HasToken())
            {
              ++matching;
            }
          }
          if (matching != 1)
            return OutputOwnerBindingStatus::INVALID;
          continue;
        }
        if (!activeToken)
          continue;
        size_t matching = 0;
        for (size_t i = 0; i < m_ownerBindings.size(); ++i)
        {
          const auto& binding = m_ownerBindings[i];
          if (binding.correlation.transitionGeneration != active->transitionGeneration ||
              binding.kind != kind || binding.lifecycle != OutputOwnerBindingLifecycle::ACTIVE ||
              !binding.requirement.HasToken() ||
              binding.requirement.token->generation != *activeToken)
            continue;
          if (kind == OutputResourceKind::SURFACE)
            prepared.terminalize.push_back(i);
          else
            prepared.retire.push_back(i);
          ++matching;
        }
        if (matching != 1)
          return OutputOwnerBindingStatus::INVALID;
      }
    }
  }
  catch (...)
  {
    return OutputOwnerBindingStatus::INVALID;
  }

  ticket = std::move(prepared);
  return OutputOwnerBindingStatus::BOUND;
}

bool VideoOutputShadowObserver::IsOwnerBindingPromotionCurrent(
    const OutputOwnerBindingPromotionTicket& ticket) const noexcept
{
  if (!ticket.IsValid() || ticket.bindingRevision != m_ownerBindingRevision ||
      !m_coordinator.IsActivationTicketCurrent(ticket.activation))
    return false;
  const auto& pending = m_coordinator.GetPending();
  return pending && m_coordinator.Correlate(pending->transitionGeneration) == ticket.correlation;
}

void VideoOutputShadowObserver::CommitOwnerBindingPromotion(
    const OutputOwnerBindingPromotionTicket& ticket) noexcept
{
  assert(ticket.IsValid() && ticket.bindingRevision == m_ownerBindingRevision);
  assert(m_coordinator.GetActive() &&
         m_coordinator.GetActive()->transitionGeneration == ticket.correlation.transitionGeneration &&
         m_coordinator.GetActive()->outputGeneration == ticket.activation.outputGeneration);
  if (!ticket.IsValid() || ticket.bindingRevision != m_ownerBindingRevision ||
      !m_coordinator.GetActive() ||
      m_coordinator.GetActive()->transitionGeneration != ticket.correlation.transitionGeneration ||
      m_coordinator.GetActive()->outputGeneration != ticket.activation.outputGeneration)
    return;

  for (const size_t index : ticket.retire)
  {
    assert(index < m_ownerBindings.size());
    if (index < m_ownerBindings.size())
      m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::RETIRING;
  }
  for (const size_t index : ticket.terminalize)
  {
    assert(index < m_ownerBindings.size());
    if (index < m_ownerBindings.size())
      m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::TERMINAL;
  }
  for (const size_t index : ticket.activate)
  {
    assert(index < m_ownerBindings.size());
    if (index < m_ownerBindings.size())
      m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::ACTIVE;
  }
  BumpOwnerBindingRevision();
}

void VideoOutputShadowObserver::BumpOwnerBindingRevision() noexcept
{
  if (m_ownerBindingRevision == std::numeric_limits<uint64_t>::max())
    m_ownerBindingRevision = 0;
  else if (m_ownerBindingRevision != 0)
    ++m_ownerBindingRevision;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::MarkOwnerBindingRetiring(
    uint64_t retirementGeneration,
    OutputResourceKind kind,
    OutputResourceToken token)
{
  if (!token.IsValid())
    return OutputOwnerBindingStatus::INVALID;
  const auto binding = std::find_if(m_ownerBindings.begin(), m_ownerBindings.end(),
                                    [retirementGeneration, kind, token](const auto& candidate)
                                    {
                                      return candidate.correlation.transitionGeneration ==
                                                 retirementGeneration &&
                                             candidate.kind == kind &&
                                             candidate.requirement.HasToken() &&
                                             candidate.requirement.token->generation ==
                                                 token.generation;
                                    });
  if (binding == m_ownerBindings.end())
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  if (binding->lifecycle == OutputOwnerBindingLifecycle::RETIRING)
    return OutputOwnerBindingStatus::DUPLICATE;

  const auto record = std::find_if(m_coordinator.GetRetiring().begin(),
                                   m_coordinator.GetRetiring().end(),
                                   [retirementGeneration](const auto& candidate)
                                   { return candidate.retirementGeneration == retirementGeneration; });
  if (record == m_coordinator.GetRetiring().end())
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  const RetiringOutputResource* resource = nullptr;
  switch (kind)
  {
    case OutputResourceKind::SURFACE: resource = &record->surface; break;
    case OutputResourceKind::METADATA: resource = &record->metadata; break;
    case OutputResourceKind::RENDER_TARGET: resource = &record->target; break;
    case OutputResourceKind::GUI_COMPOSITE: resource = &record->gui; break;
  }
  if (!resource || !resource->token || resource->token->generation != token.generation ||
      resource->state != OutputResourceRetirementState::PENDING)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  if (binding->lifecycle != OutputOwnerBindingLifecycle::ACTIVE &&
      binding->lifecycle != OutputOwnerBindingLifecycle::PENDING)
    return OutputOwnerBindingStatus::INVALID;
  binding->lifecycle = OutputOwnerBindingLifecycle::RETIRING;
  BumpOwnerBindingRevision();
  return OutputOwnerBindingStatus::BOUND;
}

OutputOwnerRetirementResult VideoOutputShadowObserver::CompleteOwnerResourceRetirement(
    uint64_t retirementGeneration,
    OutputResourceKind kind,
    OutputResourceToken token,
    OutputResourceCompletion completion)
{
  if (!token.IsValid())
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  const auto binding = std::find_if(m_ownerBindings.begin(), m_ownerBindings.end(),
                                    [retirementGeneration, kind, token](const auto& candidate)
                                    {
                                      return candidate.correlation.transitionGeneration ==
                                                 retirementGeneration &&
                                             candidate.kind == kind &&
                                             candidate.requirement.HasToken() &&
                                             candidate.requirement.token->generation ==
                                                 token.generation &&
                                             candidate.lifecycle ==
                                                 OutputOwnerBindingLifecycle::RETIRING;
                                    });
  if (binding == m_ownerBindings.end())
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};

  const auto record = std::find_if(m_coordinator.GetRetiring().begin(),
                                   m_coordinator.GetRetiring().end(),
                                   [retirementGeneration](const auto& candidate)
                                   { return candidate.retirementGeneration == retirementGeneration; });
  if (record == m_coordinator.GetRetiring().end())
  {
    if (binding->lifecycle != OutputOwnerBindingLifecycle::RETIRING)
      return {OutputOwnerRetirementStatus::STALE,
              {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
    binding->lifecycle = completion == OutputResourceCompletion::TERMINAL_SUCCESS
                             ? OutputOwnerBindingLifecycle::TERMINAL
                             : OutputOwnerBindingLifecycle::FAILED;
    BumpOwnerBindingRevision();
    return {completion == OutputResourceCompletion::TERMINAL_SUCCESS
                ? OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION
                : OutputOwnerRetirementStatus::FAILED,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  }

  const auto lifecycle = MarkOwnerBindingRetiring(retirementGeneration, kind, token);
  if (lifecycle != OutputOwnerBindingStatus::BOUND &&
      lifecycle != OutputOwnerBindingStatus::DUPLICATE)
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  const auto result = m_coordinator.CompleteRetiringResource(
      retirementGeneration, kind, token.generation, completion);
  if (result.code != OutputCoordinatorResultCode::RETIREMENT_UPDATED &&
      result.code != OutputCoordinatorResultCode::RETIREMENT_COMPLETE)
    return {OutputOwnerRetirementStatus::STALE, result};
  binding->lifecycle = completion == OutputResourceCompletion::TERMINAL_SUCCESS
                           ? OutputOwnerBindingLifecycle::TERMINAL
                           : OutputOwnerBindingLifecycle::FAILED;
  BumpOwnerBindingRevision();
  return {result.code == OutputCoordinatorResultCode::RETIREMENT_COMPLETE
              ? OutputOwnerRetirementStatus::COMPLETE
              : OutputOwnerRetirementStatus::UPDATED,
          result};
}

std::optional<OutputResourceToken> VideoOutputShadowObserver::PendingSurfaceOwnerToken(
    OutputTransitionCorrelation correlation) const noexcept
{
  const auto* binding = FindOwnerBinding(correlation, OutputResourceKind::SURFACE,
                                         OutputOwnerBindingLifecycle::PREPARED);
  return binding && binding->requirement.HasToken() ? binding->requirement.token : std::nullopt;
}

void VideoOutputShadowObserver::MarkCorrelationBindingsRetiring(
    OutputTransitionCorrelation correlation) noexcept
{
  bool changed{false};
  for (auto& binding : m_ownerBindings)
  {
    if (binding.correlation == correlation &&
        binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL &&
        binding.lifecycle != OutputOwnerBindingLifecycle::FAILED)
    {
      binding.lifecycle = OutputOwnerBindingLifecycle::RETIRING;
      changed = true;
    }
  }
  if (changed)
    BumpOwnerBindingRevision();
}

OutputCoordinatorResult VideoOutputShadowObserver::PrepareCoordinatorActivation(
    OutputTransitionCorrelation correlation,
    std::optional<OutputResourceToken> surfaceToken,
    std::optional<uint64_t> activationAttemptGeneration,
    OutputCoordinatorActivationTicket& ticket)
{
  ticket = {};
  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, correlation.transitionGeneration};
  return m_coordinator.PrepareActivation(correlation.transitionGeneration, surfaceToken,
                                         activationAttemptGeneration, ticket);
}

OutputCoordinatorResult VideoOutputShadowObserver::BeginCoordinatorDestructiveActivation(
    OutputTransitionCorrelation correlation)
{
  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, correlation.transitionGeneration};
  return m_coordinator.BeginDestructiveActivation(correlation.transitionGeneration);
}

bool VideoOutputShadowObserver::AbortCoordinatorDestructiveActivationBeforeDisposition(
    OutputTransitionCorrelation correlation, uint64_t activationAttemptGeneration) noexcept
{
  const auto& pending = m_coordinator.GetPending();
  return correlation.IsValid() && pending &&
         m_coordinator.Correlate(pending->transitionGeneration) == correlation &&
         m_coordinator.AbortDestructiveActivationBeforeDisposition(
             correlation.transitionGeneration, activationAttemptGeneration);
}

bool VideoOutputShadowObserver::RequiresCoordinatorDestructiveSurfaceActivation(
    OutputTransitionCorrelation correlation) const noexcept
{
  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return false;
  const auto changes = m_coordinator.GetActive()
                           ? ClassifyVideoOutputContractChange(m_coordinator.GetActive()->contracts,
                                                               pending->contracts)
                           : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                                           OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                                           OutputContractAction::REBUILD_RENDER_TARGET,
                                                           OutputContractAction::UPDATE_GUI_COMPOSITE};
  return changes.surface == OutputContractAction::TRANSITION_SURFACE;
}

std::optional<uint64_t> VideoOutputShadowObserver::CoordinatorDestructiveActivationAttempt(
    OutputTransitionCorrelation correlation) const noexcept
{
  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation ||
      !pending->destructiveActivation)
    return std::nullopt;
  return pending->destructiveActivation->generation;
}

bool VideoOutputShadowObserver::CoordinatorPreviousSurfaceDestroyed(
    OutputTransitionCorrelation correlation) const noexcept
{
  const auto& pending = m_coordinator.GetPending();
  return correlation.IsValid() && pending &&
         m_coordinator.Correlate(pending->transitionGeneration) == correlation &&
         pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED;
}

OutputCoordinatorResult VideoOutputShadowObserver::RecordCoordinatorSurfaceDisposition(
    OutputTransitionCorrelation correlation,
    uint64_t activationAttemptGeneration,
    PreviousSurfaceDisposition disposition)
{
  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, correlation.transitionGeneration};

  // A non-preserved destructive disposition is the exact terminal event for the old surface
  // owner. Preflight its registry identity before the coordinator removes that surface token;
  // after the coordinator accepts the disposition, lifecycle publication is bounded/no-fail.
  std::optional<size_t> terminalSurfaceBinding;
  if (disposition != PreviousSurfaceDisposition::PRESERVED && m_coordinator.GetActive())
  {
    const auto& active = *m_coordinator.GetActive();
    if (!active.resources.surface || !active.resources.surface->IsValid())
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
              correlation.transitionGeneration};
    const auto activeCorrelation = m_coordinator.Correlate(active.transitionGeneration);
    if (!activeCorrelation)
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
              correlation.transitionGeneration};
    size_t matches{};
    for (size_t i = 0; i < m_ownerBindings.size(); ++i)
    {
      const auto& binding = m_ownerBindings[i];
      if (binding.correlation == *activeCorrelation &&
          binding.kind == OutputResourceKind::SURFACE && binding.requirement.HasToken() &&
          binding.requirement.token == active.resources.surface &&
          binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE)
      {
        terminalSurfaceBinding = i;
        ++matches;
      }
    }
    if (matches != 1)
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
              correlation.transitionGeneration};
  }

  const auto result = m_coordinator.RecordPreviousSurfaceDisposition(
      correlation.transitionGeneration, activationAttemptGeneration, disposition);
  if (result.code == OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED &&
      terminalSurfaceBinding)
  {
    m_ownerBindings[*terminalSurfaceBinding].lifecycle = OutputOwnerBindingLifecycle::TERMINAL;
    BumpOwnerBindingRevision();
  }
  return result;
}

std::optional<OutputResourceToken> VideoOutputShadowObserver::PreparedSurfaceOwnerToken(
    OutputTransitionCorrelation correlation) const noexcept
{
  return PendingSurfaceOwnerToken(correlation);
}

bool VideoOutputShadowObserver::IsCoordinatorActivationCurrent(
    OutputCoordinatorActivationTicket ticket) const noexcept
{
  return m_coordinator.IsActivationTicketCurrent(ticket);
}

void VideoOutputShadowObserver::CommitCoordinatorActivation(
    OutputCoordinatorActivationTicket ticket) noexcept
{
  m_coordinator.CommitActivation(ticket);
}

void VideoOutputShadowObserver::CancelCoordinatorActivation(
    OutputCoordinatorActivationTicket ticket) noexcept
{
  m_coordinator.CancelActivation(ticket);
}

VideoOutputShadowObservation VideoOutputShadowObserver::Observe(
    const CurrentOutputMailboxEvent& event, uint64_t currentQualificationGeneration)
{
  return CommitPrepared(PrepareVideoOutputShadowEvent(event), currentQualificationGeneration);
}

PreparedVideoOutputShadowEvent PrepareVideoOutputShadowEvent(const CurrentOutputMailboxEvent& event)
{
  PreparedVideoOutputShadowEvent prepared{event, std::nullopt};
  if (event.type == CurrentOutputMailboxEventType::COMMAND && event.command &&
      event.command->preparation)
  {
    prepared.build = BuildVideoOutputContracts(event.command->policy, *event.command->preparation);
  }
  return prepared;
}

VideoOutputShadowObservation VideoOutputShadowObserver::CommitPrepared(
    const PreparedVideoOutputShadowEvent& prepared, uint64_t currentQualificationGeneration)
{
  const CurrentOutputMailboxEvent& event = prepared.event;
  VideoOutputShadowObservation observation;
  if (m_observationGeneration == std::numeric_limits<uint64_t>::max())
  {
    observation.observationGeneration = m_observationGeneration;
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::GENERATION_EXHAUSTED;
    return observation;
  }
  observation.observationGeneration = NextObservationGeneration();

  if (event.type == CurrentOutputMailboxEventType::INVALIDATION)
  {
    if (event.qualificationGeneration == 0 || currentQualificationGeneration == 0 ||
        event.qualificationGeneration != currentQualificationGeneration ||
        event.qualificationGeneration <= m_qualificationGeneration)
    {
      observation.classification = VideoOutputShadowClassification::REJECTED;
      observation.reason = VideoOutputShadowReason::STALE_MAILBOX_GENERATION;
      observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                              m_lastLoggedReason != observation.reason;
    }
    else
    {
      m_qualificationGeneration = event.qualificationGeneration;
      // Discard the old logical tuple without recycling opaque resource identities. Native
      // owners may still report terminal events carrying tokens from this coordinator lifetime.
      bool bindingsChanged{false};
      for (auto& binding : m_ownerBindings)
      {
        if (binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL &&
            binding.lifecycle != OutputOwnerBindingLifecycle::FAILED)
        {
          binding.lifecycle = OutputOwnerBindingLifecycle::RETIRING;
          bindingsChanged = true;
        }
      }
      if (bindingsChanged)
        BumpOwnerBindingRevision();
      m_coordinator = VideoOutputCoordinator{m_coordinator.GenerationState()};
      m_authorization.reset();
      m_currentCommand.reset();
      observation.classification = VideoOutputShadowClassification::STALE_INVALIDATION;
      observation.reason = VideoOutputShadowReason::NONE;
      observation.shouldLog = m_lastLoggedClassification != observation.classification;
    }
  }
  else if (!event.command || currentQualificationGeneration == 0 ||
           event.qualificationGeneration != currentQualificationGeneration ||
           event.qualificationGeneration != m_qualificationGeneration ||
           event.command->qualificationGeneration != event.qualificationGeneration)
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::STALE_MAILBOX_GENERATION;
    observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                            m_lastLoggedReason != observation.reason;
  }
  else if (!event.command->IsTransportValid())
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::INVALID_COMMAND_TRANSPORT;
    observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                            m_lastLoggedReason != observation.reason;
  }
  else if (!event.command->preparation)
  {
    // A direct output signal has complete current-output authority but does not create an
    // adapter-preparation transition. Keep its exact immutable transport command after the
    // one-shot mailbox is consumed so asynchronous image-description READY can revalidate it.
    m_authorization = event.command->authorization;
    m_currentCommand = event.command;
    if (event.command->authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL)
    {
      // Canonical idle SDR is an explicit non-presentation successor. It has
      // no frame target or adapter bundle by design, but remains complete
      // logical output authority while the platform owns physical completion.
      observation.classification = VideoOutputShadowClassification::SYSTEM_NEUTRAL_IDLE;
      observation.reason = VideoOutputShadowReason::NONE;
    }
    else
    {
      observation.classification = VideoOutputShadowClassification::REJECTED;
      observation.reason = VideoOutputShadowReason::MISSING_ADAPTER_PREPARATION;
    }
    observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                            m_lastLoggedReason != observation.reason;
  }
  else if (!prepared.build)
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::CONTRACT_BUILD_REJECTED;
    observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                            m_lastLoggedReason != observation.reason;
  }
  else
  {
    const auto& built = *prepared.build;
    observation.buildStatus = built.status;
    if (!built.IsValid())
    {
      observation.classification = VideoOutputShadowClassification::REJECTED;
      observation.reason = VideoOutputShadowReason::CONTRACT_BUILD_REJECTED;
      observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                              m_lastLoggedReason != observation.reason;
    }
    else if (m_coordinator.GetPending() &&
             HasSameVideoOutputContracts(m_coordinator.GetPending()->contracts, built.contracts))
    {
      observation.classification = VideoOutputShadowClassification::UNCHANGED;
      m_authorization = event.command->authorization;
      m_currentCommand = event.command;
      observation.transitionGeneration = m_coordinator.GetPending()->transitionGeneration;
      observation.correlation = m_coordinator.Correlate(*observation.transitionGeneration);
      observation.shouldLog = false;
    }
    else
    {
      const auto previousPending = m_coordinator.GetPending();
      const auto previousCorrelation =
          previousPending ? m_coordinator.Correlate(previousPending->transitionGeneration)
                          : std::nullopt;
      const bool replacing = previousPending.has_value();
      const auto requested =
          m_coordinator.Request(event.command->authorization, built.contracts, 0);
      if (requested.code != OutputCoordinatorResultCode::REQUESTED &&
          requested.code != OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING)
      {
        observation.classification = VideoOutputShadowClassification::REJECTED;
        observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
      }
      else
      {
        if (requested.cancelledTransitionGeneration && previousCorrelation)
          MarkCorrelationBindingsRetiring(*previousCorrelation);
        observation.classification = replacing ? VideoOutputShadowClassification::CONTRACT_CHANGED
                                               : VideoOutputShadowClassification::NEW_AUTHORIZATION;
        observation.transitionGeneration = requested.transitionGeneration;
        observation.correlation = requested.correlation;
        m_authorization = event.command->authorization;
        m_currentCommand = event.command;
        static_cast<void>(TryMarkCoordinatorReady());
      }
      observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                              m_lastLoggedReason != observation.reason;
    }
  }

  if (observation.shouldLog)
  {
    m_lastLoggedClassification = observation.classification;
    m_lastLoggedReason = observation.reason;
  }
  return observation;
}

} // namespace KODI::VIDEO
