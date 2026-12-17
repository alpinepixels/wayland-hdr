/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoOutputShadow.h"

#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>
#include <cassert>
#include <iterator>
#include <limits>
#include <mutex>

namespace KODI::VIDEO
{
CurrentOutputInvalidationProvenance CurrentOutputInvalidationProvenance::Capture(
    const VideoOutputCoordinator& coordinator)
{
  CurrentOutputInvalidationProvenance result;
  result.coordinator = coordinator.GenerationState();
  if (const auto& active = coordinator.GetActive())
  {
    result.active = ActiveRecord{active->ownerIdentity,
                                 active->outputGeneration,
                                 active->authorization.owner,
                                 active->authorization.identity,
                                 active->authorization.rendererGeneration,
                                 active->authorization.displayGeneration,
                                 active->authorization.settingsGeneration,
                                 active->authorization.runtimeOutputRequest,
                                 active->targetUse,
                                 active->transitionProvenance,
                                 active->physicalAvailability,
                                 active->resources};
  }
  if (const auto& pending = coordinator.GetPending())
  {
    const auto correlation = coordinator.Correlate(pending->transitionGeneration);
    if (correlation)
      result.pending = PendingRecord{*correlation, pending->authorization.targetUse};
  }
  result.retiring.reserve(coordinator.GetRetiring().size());
  for (const auto& retiring : coordinator.GetRetiring())
  {
    result.retiring.push_back({retiring.retirementGeneration,
                               retiring.outputGeneration,
                               retiring.targetUse,
                               retiring.ownerIdentity,
                               retiring.state,
                               retiring.surface,
                               retiring.metadata,
                               retiring.target,
                               retiring.runtimeOutputTarget,
                               retiring.gui});
  }
  return result;
}

bool CurrentOutputInvalidationProvenance::Matches(
    const VideoOutputCoordinator& coordinator) const
{
  const auto current = Capture(coordinator);
  return this->coordinator.coordinatorLifetimeIdentity ==
             current.coordinator.coordinatorLifetimeIdentity &&
         this->coordinator.transitionGeneration == current.coordinator.transitionGeneration &&
         this->coordinator.outputGeneration == current.coordinator.outputGeneration &&
         this->coordinator.activationAttemptGeneration ==
             current.coordinator.activationAttemptGeneration &&
         this->coordinator.resourceTokenGeneration == current.coordinator.resourceTokenGeneration &&
         this->coordinator.activeOwnerGeneration == current.coordinator.activeOwnerGeneration &&
         active == current.active && pending == current.pending && retiring == current.retiring;
}

namespace
{
uint64_t AdvanceOrInvalidate(uint64_t value)
{
  return value == std::numeric_limits<uint64_t>::max() ? 0 : value + 1;
}

const RetiringOutputResource* RetiringResource(const RetiringOutputRecord& record,
                                               OutputResourceKind kind)
{
  switch (kind)
  {
    case OutputResourceKind::SURFACE: return &record.surface;
    case OutputResourceKind::METADATA: return &record.metadata;
    case OutputResourceKind::RENDER_TARGET: return &record.target;
    case OutputResourceKind::RUNTIME_OUTPUT_TARGET: return &record.runtimeOutputTarget;
    case OutputResourceKind::GUI_COMPOSITE: return &record.gui;
  }
  return nullptr;
}

bool SameSealedOwnerBinding(const OutputOwnerResourceBinding& left,
                            const OutputOwnerResourceBinding& right) noexcept
{
  return left.correlation == right.correlation && left.currentOwner == right.currentOwner &&
         left.kind == right.kind && left.requirement.state == right.requirement.state &&
         left.requirement.token == right.requirement.token &&
         left.ownerResourceGeneration == right.ownerResourceGeneration &&
         left.ownerInstanceIdentity == right.ownerInstanceIdentity &&
         left.creationOwnerInstanceIdentity == right.creationOwnerInstanceIdentity &&
         left.lifecycle == right.lifecycle;
}

// A forced VIDEO_GUI successor can be opened by the first picture after a flush/requalification,
// before any picture has been admitted on the successor runtime. That record's authorization then
// names a picture the candidate never executed, while activation preparation requires the pending
// authorization to be the exact frame whose T qualified the candidate. The first exact
// candidate-frame command therefore takes the transition over through ordinary coordinator
// replacement (CANCELLED_OLDER_PENDING + MarkCorrelationBindingsRetiring). Later candidate
// pictures join the candidate-owned transition unchanged.
bool CandidateFrameSupersedesPendingAuthorization(
    const PendingOutputRecord& pending,
    const CurrentOutputAuthorizationCommand& incoming,
    const std::optional<CurrentOutputAuthorizationCommand>& current) noexcept
{
  if (!incoming.candidateFrameAuthorization || !incoming.candidatePreparationScope ||
      (current && current->candidateFrameAuthorization) ||
      !pending.contracts.videoRenderTargetRequired || pending.destructiveActivation ||
      (pending.state != PendingOutputState::REQUESTED &&
       pending.state != PendingOutputState::READY) ||
      pending.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      incoming.authorization.owner != OutputAuthorizationOwner::PRESENTATION)
    return false;
  const auto& pendingPicture = pending.authorization.identity;
  const auto& incomingPicture = incoming.authorization.identity;
  // An ordinary scheduler command can open a pending transition before the
  // same picture acquires its exact candidate presentation target. Equal
  // source identity does not make those authorizations interchangeable.
  // Transfer ownership through the existing coordinator replacement path.
  const bool sameSourceTargetQualification =
      pendingPicture.sequence == incomingPicture.sequence &&
      pending.authorization.handle == incoming.authorization.handle &&
      !pending.authorization.targetUse &&
      incoming.authorization.targetUse &&
      incoming.authorization.targetUse->IsValid() &&
      incoming.authorization.targetUse->targetGeneration ==
          incoming.candidatePreparationScope->presentationGeneration &&
      incoming.authorization.targetUse->targetIdentity ==
          incoming.candidatePreparationScope->presentationIdentity;

  return pendingPicture.epoch == incomingPicture.epoch &&
         pendingPicture.timelineGeneration == incomingPicture.timelineGeneration &&
         (pendingPicture.sequence < incomingPicture.sequence ||
          sameSourceTargetQualification);
}

// A successor command may be the first command to name the exact PREPARING VIDEO_GUI target,
// while later ordinary RenderManager pictures still carry predecessor output facts. Those
// predecessor commands can describe a different render-target extent and must not replace the
// already correlated candidate transaction. Keep the candidate authorization current until an
// exact candidate-scoped frame, a new stream/timeline, or a terminal coordinator result arrives.
bool RoutinePredecessorFrameDuringCandidateSuccessor(
    const PendingOutputRecord& pending,
    const CurrentOutputAuthorizationCommand& incoming,
    const std::optional<CurrentOutputAuthorizationCommand>& current) noexcept
{
  if (!current || incoming.candidatePreparationScope ||
      incoming.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      !current->candidatePreparationScope || !current->authorization.targetUse ||
      !pending.authorization.targetUse ||
      pending.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      pending.contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
      !pending.contracts.videoRenderTargetRequired ||
      pending.state == PendingOutputState::ACTIVATION_FAILED_PRESERVED)
    return false;

  const auto& scope = *current->candidatePreparationScope;
  const auto& candidateAuthorization = current->authorization;
  const auto& pendingAuthorization = pending.authorization;
  const auto& incomingIdentity = incoming.authorization.identity;
  const auto& candidateIdentity = candidateAuthorization.identity;
  const bool exactRetainedSdrFrameAuthorization =
      scope.desiredOutputState.encoding == OutputEncoding::SDR_BT709 &&
      scope.desiredOutputState.mode == VideoOutputMode::SDR &&
      scope.imageDescriptionResourceGeneration == 0 &&
      current->candidateFrameAuthorization &&
      current->IsTransportValid() &&
      current->candidateFrameAuthorization->frameIdentity == candidateIdentity &&
      current->candidateFrameAuthorization->frameHandle == candidateAuthorization.handle &&
      scope.sourceIdentity.epoch == candidateIdentity.epoch &&
      scope.sourceIdentity.timelineGeneration == candidateIdentity.timelineGeneration &&
      current->candidateFrameAuthorization->candidateScope.sourceIdentity.sequence <=
          scope.sourceIdentity.sequence &&
      HasSameQualifiedOutputPolicyContract(current->policy, incoming.policy);

  // The PQ candidate's immutable first-frame authorization may precede the rolling
  // preparation-scope frontier. Only its already correlated exact target may defer
  // routine predecessor commands; a policy, stream or physical-target change cannot.
  const bool exactRetainedPqFrameAuthorization =
      scope.desiredOutputState.encoding == OutputEncoding::PQ_BT2020 &&
      scope.desiredOutputState.mode == VideoOutputMode::HDR_PQ &&
      current->candidateFrameAuthorization && current->IsTransportValid() &&
      HasSameQualifiedOutputPolicyContract(current->policy, incoming.policy);

  const bool candidateBindingExact =
      scope.IsValid() &&
      (scope.sourceIdentity == candidateIdentity || exactRetainedSdrFrameAuthorization ||
       exactRetainedPqFrameAuthorization) &&
      scope.presentationGeneration == current->authorization.targetUse->targetGeneration &&
      scope.presentationIdentity == current->authorization.targetUse->targetIdentity &&
      pendingAuthorization.identity == candidateIdentity &&
      pendingAuthorization.handle == candidateAuthorization.handle &&
      pendingAuthorization.targetUse == candidateAuthorization.targetUse;
  const bool sameStream = incomingIdentity.epoch == candidateIdentity.epoch &&
                          incomingIdentity.timelineGeneration ==
                              candidateIdentity.timelineGeneration;
  const bool advancesOrRepeatsSource = incomingIdentity.sequence >= candidateIdentity.sequence;
  const bool defer = candidateBindingExact && sameStream && advancesOrRepeatsSource;
  return defer;
}
} // namespace

SystemNeutralOutputCompletionLedger::Entry* SystemNeutralOutputCompletionLedger::FindExact(
    const CurrentOutputAuthorizationCommand& command) noexcept
{
  const auto it = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& entry)
  {
    return HasSameQualifiedOutputCommand(entry.command, command);
  });
  return it == m_entries.end() ? nullptr : &*it;
}

const SystemNeutralOutputCompletionLedger::Entry*
SystemNeutralOutputCompletionLedger::FindExact(
    const CurrentOutputAuthorizationCommand& command) const noexcept
{
  const auto it = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& entry)
  {
    return HasSameQualifiedOutputCommand(entry.command, command);
  });
  return it == m_entries.end() ? nullptr : &*it;
}

bool SystemNeutralOutputCompletionLedger::HasConflictingIdentity(
    const CurrentOutputAuthorizationCommand& command) const noexcept
{
  return std::any_of(m_entries.begin(), m_entries.end(), [&](const Entry& entry)
  {
    return entry.command.mailboxGeneration == command.mailboxGeneration &&
           entry.command.qualificationGeneration == command.qualificationGeneration;
  });
}

SystemNeutralOutputCompletionLedgerResult SystemNeutralOutputCompletionLedger::Prepare(
    const CurrentOutputAuthorizationCommand& command)
{
  if (!command.IsTransportValid() ||
      command.authorization.owner != OutputAuthorizationOwner::SYSTEM_NEUTRAL ||
      command.preparation || command.guiPreparation)
    return SystemNeutralOutputCompletionLedgerResult::INVALID;

  std::scoped_lock lock(m_mutex);
  if (m_cancelled)
    return SystemNeutralOutputCompletionLedgerResult::CANCELLED;
  if (Entry* entry = FindExact(command))
  {
    if (entry->result == SystemNeutralOutputCompletionLedgerResult::PREPARED ||
        entry->result == SystemNeutralOutputCompletionLedgerResult::ACCEPTED)
      return SystemNeutralOutputCompletionLedgerResult::DUPLICATE;
    return SystemNeutralOutputCompletionLedgerResult::STALE;
  }
  if (HasConflictingIdentity(command))
    return SystemNeutralOutputCompletionLedgerResult::STALE;

  try
  {
    m_entries.push_back({command, SystemNeutralOutputCompletionLedgerResult::PREPARED});
  }
  catch (...)
  {
    return SystemNeutralOutputCompletionLedgerResult::INVALID;
  }
  return SystemNeutralOutputCompletionLedgerResult::PREPARED;
}

SystemNeutralOutputCompletionLedgerResult SystemNeutralOutputCompletionLedger::Accept(
    const CurrentOutputAuthorizationCommand& command)
{
  std::scoped_lock lock(m_mutex);
  Entry* entry = FindExact(command);
  if (!entry)
    return SystemNeutralOutputCompletionLedgerResult::STALE;
  if (entry->result == SystemNeutralOutputCompletionLedgerResult::ACCEPTED)
    return SystemNeutralOutputCompletionLedgerResult::DUPLICATE;
  if (entry->result != SystemNeutralOutputCompletionLedgerResult::PREPARED || m_cancelled)
    return SystemNeutralOutputCompletionLedgerResult::STALE;
  entry->result = SystemNeutralOutputCompletionLedgerResult::ACCEPTED;
  return entry->result;
}

SystemNeutralOutputCompletionLedgerResult SystemNeutralOutputCompletionLedger::RejectAdmission(
    const CurrentOutputAuthorizationCommand& command)
{
  std::scoped_lock lock(m_mutex);
  Entry* entry = FindExact(command);
  if (!entry || entry->result != SystemNeutralOutputCompletionLedgerResult::PREPARED)
    return SystemNeutralOutputCompletionLedgerResult::STALE;
  entry->result = SystemNeutralOutputCompletionLedgerResult::CANCELLED;
  return entry->result;
}

SystemNeutralOutputCompletionLedgerResult SystemNeutralOutputCompletionLedger::Complete(
    const CurrentOutputAuthorizationCommand& command, bool physicalSuccess)
{
  std::scoped_lock lock(m_mutex);
  Entry* entry = FindExact(command);
  if (!entry || entry->result != SystemNeutralOutputCompletionLedgerResult::ACCEPTED)
    return SystemNeutralOutputCompletionLedgerResult::STALE;
  entry->result = physicalSuccess
                      ? SystemNeutralOutputCompletionLedgerResult::COMPLETED_SUCCESS
                      : SystemNeutralOutputCompletionLedgerResult::COMPLETED_FAILURE;
  return entry->result;
}

SystemNeutralOutputCompletionLedgerResult SystemNeutralOutputCompletionLedger::Cancel(
    const CurrentOutputAuthorizationCommand& command)
{
  if (!command.IsTransportValid() ||
      command.authorization.owner != OutputAuthorizationOwner::SYSTEM_NEUTRAL)
    return SystemNeutralOutputCompletionLedgerResult::INVALID;

  std::scoped_lock lock(m_mutex);
  Entry* entry = FindExact(command);
  if (!entry || entry->result != SystemNeutralOutputCompletionLedgerResult::ACCEPTED)
    return SystemNeutralOutputCompletionLedgerResult::STALE;
  entry->result = SystemNeutralOutputCompletionLedgerResult::CANCELLED;
  return entry->result;
}

void SystemNeutralOutputCompletionLedger::CancelPending() noexcept
{
  std::scoped_lock lock(m_mutex);
  m_cancelled = true;
  for (auto& entry : m_entries)
  {
    if (entry.result == SystemNeutralOutputCompletionLedgerResult::PREPARED ||
        entry.result == SystemNeutralOutputCompletionLedgerResult::ACCEPTED)
      entry.result = SystemNeutralOutputCompletionLedgerResult::CANCELLED;
  }
}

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
          {CurrentOutputMailboxEventType::COMMAND, command.qualificationGeneration, command, true,
           CurrentOutputInvalidationMode::DISCARD_COORDINATOR, std::nullopt});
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

CurrentOutputMailboxResult CurrentOutputAuthorizationMailbox::Invalidate(
    CurrentOutputInvalidationMode mode,
    std::optional<CurrentOutputInvalidationProvenance> provenance)
{
  const uint64_t generation = AdvanceOrInvalidate(m_qualificationGeneration);
  if (generation == 0)
    return CurrentOutputMailboxResult::GENERATION_EXHAUSTED;

  if (m_activationDeferral)
  {
    try
    {
      m_activationDeferredEvents.push_back(
          {CurrentOutputMailboxEventType::INVALIDATION, generation, std::nullopt, false, mode,
           provenance});
    }
    catch (...)
    {
      return CurrentOutputMailboxResult::ALLOCATION_FAILED;
    }
  }
  m_qualificationGeneration = generation;
  m_latestCommand.reset();
  if (!m_activationDeferral)
  {
    m_pendingInvalidation = generation;
    m_pendingInvalidationMode = mode;
    m_pendingInvalidationProvenance = std::move(provenance);
  }
  return m_activationDeferral ? CurrentOutputMailboxResult::DEFERRED
                              : CurrentOutputMailboxResult::INVALIDATED;
}

void CurrentOutputAuthorizationMailbox::DisallowPendingTimelineRebind() noexcept
{
  using Mode = CurrentOutputInvalidationMode;
  if (!m_activationDeferredEvents.empty())
  {
    auto& front = m_activationDeferredEvents.front();
    if (front.type == CurrentOutputMailboxEventType::INVALIDATION &&
        front.invalidationMode == Mode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE)
      front.invalidationMode = Mode::REQUALIFY_COMMITTED_OUTPUT;
  }
  else if (m_pendingInvalidation &&
           m_pendingInvalidationMode == Mode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE)
    m_pendingInvalidationMode = Mode::REQUALIFY_COMMITTED_OUTPUT;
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
                                     *m_pendingInvalidation, std::nullopt, false,
                                     m_pendingInvalidationMode,
                                     m_pendingInvalidationProvenance};
  }
  if (!m_latestCommand)
    return std::nullopt;

  return CurrentOutputMailboxEvent{CurrentOutputMailboxEventType::COMMAND,
                                   m_latestCommand->qualificationGeneration, m_latestCommand, false,
                                   CurrentOutputInvalidationMode::DISCARD_COORDINATOR, std::nullopt};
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
    m_pendingInvalidationMode = CurrentOutputInvalidationMode::DISCARD_COORDINATOR;
    m_pendingInvalidationProvenance.reset();
    return true;
  }

  m_latestCommand.reset();
  return true;
}

CurrentOutputMailboxResult CurrentOutputAuthorizationMailbox::TransferSystemNeutralToPlatform(
    const CurrentOutputAuthorizationCommand& command)
{
  if (!command.IsTransportValid() ||
      command.authorization.owner != OutputAuthorizationOwner::SYSTEM_NEUTRAL)
    return CurrentOutputMailboxResult::EMPTY;
  const auto event = Peek();
  if (!event || event->type != CurrentOutputMailboxEventType::COMMAND || !event->command ||
      !HasSameQualifiedOutputCommand(*event->command, command) ||
      !m_activationDeferredEvents.empty() || m_activationDeferral || m_pendingInvalidation)
    return CurrentOutputMailboxResult::EMPTY;
  return Consume(*event) ? CurrentOutputMailboxResult::TRANSFERRED_TO_PLATFORM
                         : CurrentOutputMailboxResult::EMPTY;
}

bool CurrentOutputAuthorizationMailbox::Matches(const CurrentOutputMailboxEvent& event) const
{
  if (!m_activationDeferredEvents.empty())
  {
    const auto& front = m_activationDeferredEvents.front();
    if (front.type != event.type || front.qualificationGeneration != event.qualificationGeneration)
      return false;
    if (front.type == CurrentOutputMailboxEventType::INVALIDATION)
      return !event.requiresPlatformHandoff &&
             front.invalidationMode == event.invalidationMode;
    return front.command && event.command &&
           front.command->mailboxGeneration == event.command->mailboxGeneration &&
           front.requiresPlatformHandoff == event.requiresPlatformHandoff;
  }
  if (event.type == CurrentOutputMailboxEventType::INVALIDATION)
    return m_pendingInvalidation &&
           *m_pendingInvalidation == event.qualificationGeneration &&
           m_pendingInvalidationMode == event.invalidationMode;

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

void CurrentOutputAuthorizationMailbox::EndActivationDeferralAfterValidation(
    OutputTransitionCorrelation correlation) noexcept
{
  assert(m_activationDeferral && *m_activationDeferral == correlation);
  m_activationDeferral.reset();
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
                          resource ? std::optional<uint64_t>{resource->generation} : std::nullopt,
                          resource && resource->ownerInstanceIdentity.IsValid()
                              ? std::optional{resource->ownerInstanceIdentity}
                              : std::nullopt);
}

OutputOwnerBindingStatus VideoOutputShadowObserver::RegisterRuntimeOutputOwnersCandidate(
    OutputTransitionCorrelation correlation,
    OutputOwnerInstanceIdentity ownerIdentity,
    std::optional<GuiCompositeResourceIdentity> directGuiOwner)
{
  const auto& pending = m_coordinator.GetPending();
  const auto rejectInvalid = [&](uint64_t predicate, const char* predicateName,
                                 int coordinatorCode = -1)
  {
    const auto pendingCorrelation =
        pending ? m_coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
    const auto& boundRuntimeTarget =
        pending ? pending->preparedResources.runtimeOutputTarget : std::nullopt;
    const std::array<uint64_t, 7> key{
        correlation.coordinatorLifetimeIdentity.value, correlation.transitionGeneration,
        ownerIdentity.value, predicate,
        static_cast<uint64_t>(pending ? static_cast<int>(pending->state) + 1 : 0),
        static_cast<uint64_t>(coordinatorCode + 2),
        static_cast<uint64_t>(boundRuntimeTarget.has_value())};
    if ((!m_lastRuntimeOwnerRegistrationFailureKeyValid ||
         key != m_lastRuntimeOwnerRegistrationFailureKey))
    {
      m_lastRuntimeOwnerRegistrationFailureKey = key;
      m_lastRuntimeOwnerRegistrationFailureKeyValid = true;
      CLog::Log(LOGWARNING,
                "OUTPUT-RUNTIME-OWNER-REGISTRATION result=INVALID predicate={} "
                "correlation={}:{} requestedOwner={} pendingPresent={} pendingState={} "
                "pendingCorrelation={}:{} activeOwner={} pendingTargetUse={} "
                "pendingTargetGeneration={} pendingDrawable={} "
                "runtimeTargetAlreadyBound={} runtimeTargetState={} runtimeTargetToken={} "
                "coordinatorResult={}",
                predicateName, correlation.coordinatorLifetimeIdentity.value,
                correlation.transitionGeneration, ownerIdentity.value, pending.has_value(),
                pending ? static_cast<int>(pending->state) : -1,
                pendingCorrelation ? pendingCorrelation->coordinatorLifetimeIdentity.value : 0,
                pendingCorrelation ? pendingCorrelation->transitionGeneration : 0,
                m_coordinator.GetActive() ? m_coordinator.GetActive()->ownerIdentity.value : 0,
                pending && pending->authorization.targetUse.has_value(),
                pending && pending->authorization.targetUse
                    ? pending->authorization.targetUse->targetGeneration.value
                    : 0,
                pending && pending->authorization.targetUse
                    ? pending->authorization.targetUse->targetIdentity.drawable.value
                    : 0,
                boundRuntimeTarget.has_value(),
                boundRuntimeTarget ? static_cast<int>(boundRuntimeTarget->state) : -1,
                boundRuntimeTarget && boundRuntimeTarget->token
                    ? boundRuntimeTarget->token->generation
                    : 0,
                coordinatorCode);
    }
    return OutputOwnerBindingStatus::INVALID;
  };
  if (!correlation.IsValid() || !ownerIdentity.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return rejectInvalid(1, "CORRELATION_OWNER_OR_PENDING_MISMATCH");
  if (directGuiOwner &&
      (!directGuiOwner->IsValid() || directGuiOwner->ownerInstanceIdentity != ownerIdentity))
    return rejectInvalid(2, "DIRECT_GUI_OWNER_IDENTITY_MISMATCH");
  if (directGuiOwner)
  {
    if (!m_currentCommand || !m_currentCommand->candidatePreparationScope ||
        !m_currentCommand->preparation)
      return rejectInvalid(3, "DIRECT_GUI_COMMAND_SCOPE_ABSENT");
    const auto& scope = *m_currentCommand->candidatePreparationScope;
    const auto& gui = m_currentCommand->preparation->gui;
    if (!scope.IsValid() || gui.encoding != GuiCompositeEncoding::SDR_DIRECT ||
        gui.preparedResourceGeneration != 0 ||
        scope.runtimeCandidateOwner != ownerIdentity ||
        scope.runtimeCandidateOwner != directGuiOwner->ownerInstanceIdentity ||
        scope.runtimeGeneration != directGuiOwner->generation ||
        scope.desiredOutputState.encoding != OutputEncoding::SDR_BT709 ||
        scope.desiredOutputState.mode != VideoOutputMode::SDR)
      return rejectInvalid(4, "DIRECT_GUI_SCOPE_CONTRACT_MISMATCH");
  }

  const auto changes = m_coordinator.GetActive()
                           ? ClassifyVideoOutputContractChange(m_coordinator.GetActive()->contracts,
                                                               pending->contracts)
                           : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                                           OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                                           OutputContractAction::REBUILD_RENDER_TARGET,
                                                           OutputContractAction::UPDATE_GUI_COMPOSITE};
  const bool surfaceRequired = changes.surface != OutputContractAction::NONE;
  const auto* surfaceBinding = surfaceRequired
                                   ? FindOwnerBinding(correlation, OutputResourceKind::SURFACE,
                                                      OutputOwnerBindingLifecycle::PREPARED)
                                   : nullptr;
  const auto* outputTargetBinding = FindOwnerBinding(
      correlation, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
      OutputOwnerBindingLifecycle::PREPARED);
  const auto* guiBinding = FindOwnerBinding(correlation, OutputResourceKind::GUI_COMPOSITE,
                                            OutputOwnerBindingLifecycle::PENDING);
  if ((surfaceBinding && surfaceBinding->ownerInstanceIdentity != ownerIdentity) ||
      (outputTargetBinding && outputTargetBinding->ownerInstanceIdentity != ownerIdentity) ||
      (directGuiOwner && guiBinding &&
       (guiBinding->ownerResourceGeneration != directGuiOwner->generation ||
        guiBinding->ownerInstanceIdentity != ownerIdentity)))
    return OutputOwnerBindingStatus::CONFLICT;

  const bool surfaceAndTargetAlreadyBound = outputTargetBinding &&
                                            (!surfaceRequired || surfaceBinding);
  const bool guiAlreadyBound = !directGuiOwner || guiBinding;
  if (surfaceAndTargetAlreadyBound && guiAlreadyBound)
  {
    return OutputOwnerBindingStatus::DUPLICATE;
  }
  const bool requestable = pending->state == PendingOutputState::REQUESTED ||
                           pending->state == PendingOutputState::READY;
  const bool retryAfterSurfaceDisposition =
      pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED &&
      pending->destructiveActivation && pending->destructiveActivation->previousSurface &&
      *pending->destructiveActivation->previousSurface != PreviousSurfaceDisposition::PRESERVED;
  if (!requestable && !retryAfterSurfaceDisposition)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  std::optional<OutputResourceToken> surfaceToken;
  std::optional<OutputResourceToken> targetToken;
  if (surfaceRequired && !surfaceBinding)
  {
    surfaceToken = m_coordinator.AllocateResourceToken();
    if (!surfaceToken)
      return OutputOwnerBindingStatus::TOKEN_EXHAUSTED;
  }
  if (!outputTargetBinding)
  {
    targetToken = m_coordinator.AllocateResourceToken();
    if (!targetToken)
      return OutputOwnerBindingStatus::TOKEN_EXHAUSTED;
  }
  m_ownerBindings.reserve(m_ownerBindings.size() + static_cast<size_t>(surfaceToken.has_value()) +
                          static_cast<size_t>(targetToken.has_value()));
  if (targetToken)
  {
    const auto bound = m_coordinator.BindRuntimeOutputTarget(
        correlation.transitionGeneration, OutputResourceRequirement::Ready(*targetToken));
    if (bound.code != OutputCoordinatorResultCode::READY)
      return rejectInvalid(5, "BIND_RUNTIME_OUTPUT_TARGET_REJECTED",
                           static_cast<int>(bound.code));
  }
  if (surfaceToken)
    m_ownerBindings.push_back({correlation, {}, OutputResourceKind::SURFACE,
                               OutputResourceRequirement::Ready(*surfaceToken), std::nullopt,
                               ownerIdentity, ownerIdentity,
                               OutputOwnerBindingLifecycle::PREPARED});
  if (targetToken)
  {
    m_ownerBindings.push_back({correlation, {},
                               OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                               OutputResourceRequirement::Ready(*targetToken), std::nullopt,
                               ownerIdentity, ownerIdentity,
                               OutputOwnerBindingLifecycle::PREPARED});
  }
  if (surfaceToken || targetToken)
  {
    BumpOwnerBindingRevision();
    // A new candidate under the same request revokes the cancellation proof.
    if (m_cancelledRuntimeCandidate &&
        m_cancelledRuntimeCandidate->correlation == correlation)
      m_cancelledRuntimeCandidate.reset();
  }
  if (directGuiOwner && !guiAlreadyBound)
  {
    const auto status = ReportGuiOwnerReady(correlation, directGuiOwner);
    if (status == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE ||
        status == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET ||
        status == OutputOwnerBindingStatus::INVALID ||
        status == OutputOwnerBindingStatus::TOKEN_EXHAUSTED ||
        status == OutputOwnerBindingStatus::STALE_TRANSITION ||
        status == OutputOwnerBindingStatus::CONFLICT)
      return status;
  }
  // The native owner is concrete and retained by this staged candidate now; host/runtime
  // authority publication is deliberately not part of resource readiness.
  const auto readiness = TryMarkCoordinatorReady();
  if (readiness == OutputOwnerBindingStatus::INVALID)
    return rejectInvalid(6, "COORDINATOR_READINESS_REJECTED");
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
         binding.kind != OutputResourceKind::RUNTIME_OUTPUT_TARGET) ||
        binding.ownerInstanceIdentity != ownerIdentity ||
        binding.lifecycle != OutputOwnerBindingLifecycle::PREPARED)
      continue;
    found = true;
    if (binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
        binding.requirement.HasToken())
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
         binding.kind != OutputResourceKind::RUNTIME_OUTPUT_TARGET) ||
        binding.ownerInstanceIdentity != ownerIdentity ||
        binding.lifecycle != OutputOwnerBindingLifecycle::PREPARED)
      continue;
    binding.lifecycle = OutputOwnerBindingLifecycle::TERMINAL;
    changed = true;
  }
  if (changed)
  {
    BumpOwnerBindingRevision();
    const auto& after = m_coordinator.GetPending();
    if (after && after->state == PendingOutputState::REQUESTED &&
        m_coordinator.Correlate(after->transitionGeneration) == correlation)
      m_cancelledRuntimeCandidate = CancelledRuntimeCandidate{correlation, ownerIdentity};
  }
  return OutputOwnerBindingStatus::BOUND;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::CancelUnsubmittedVideoGuiCandidate(
    const OutputCoordinatorActivationReservation& reservation,
    OutputOwnerInstanceIdentity ownerIdentity,
    OutputSurfaceEncoding expectedEncoding) noexcept
{
  const bool terminalSdr = expectedEncoding == OutputSurfaceEncoding::SDR;
  if (!reservation.IsValid() || !ownerIdentity.IsValid() ||
      (!terminalSdr && expectedEncoding != OutputSurfaceEncoding::PQ) ||
      (terminalSdr && !reservation.physicalPlan.destructiveActivationRequired))
    return OutputOwnerBindingStatus::INVALID;
  const auto& pending = m_coordinator.GetPending();
  const auto correlation = pending ? m_coordinator.Correlate(pending->transitionGeneration)
                                   : std::nullopt;
  if (!pending || correlation != reservation.correlation ||
      pending->state != (terminalSdr ? PendingOutputState::PREVIOUS_SURFACE_DESTROYED
                                     : PendingOutputState::READY) ||
      pending->contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
      pending->contracts.surface.encoding != expectedEncoding ||
      !IsCoordinatorActivationCurrent(reservation.coordinator) ||
      !IsOwnerBindingPromotionCurrent(reservation.ownerBindings))
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  CancelCoordinatorActivation(reservation.coordinator);
  const auto ownerStatus =
      CancelRuntimeOutputOwnersCandidate(reservation.correlation, ownerIdentity);
  if (ownerStatus != OutputOwnerBindingStatus::BOUND)
    return ownerStatus;

  // Bindings remain addressable by the cancelled correlation while their native owners retire.
  // The coordinator's prepared resources are independently retired before its pending request is
  // removed; no successor can reuse these tokens.
  MarkCorrelationBindingsRetiring(reservation.correlation);
  m_coordinator.CancelPendingForReplacement();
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
    case OutputResourceKind::METADATA:
      action = RequiresMetadataOwnerReplacement(changes, *pending)
                   ? OutputContractAction::UPDATE_IMAGE_DESCRIPTION
                   : OutputContractAction::NONE;
      break;
    case OutputResourceKind::RENDER_TARGET: action = changes.target; break;
    case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
      return OutputOwnerBindingStatus::INVALID;
    case OutputResourceKind::GUI_COMPOSITE:
      action = RequiresGuiCompositeOwnerReplacement(changes, *pending)
                   ? OutputContractAction::UPDATE_GUI_COMPOSITE
                   : OutputContractAction::NONE;
      break;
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
    if (!m_currentCommand)
      return OutputOwnerBindingStatus::INVALID;
    if (m_currentCommand->authorization.owner ==
        OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST)
    {
      const auto& scope = m_currentCommand->runtimeOutputCandidateScope;
      const uint64_t expectedGeneration =
          !scope ? 0 : kind == OutputResourceKind::METADATA
                             ? scope->imageDescriptionResourceGeneration
                             : scope->runtimeGeneration;
      const bool nativeSdrWithoutImageDescription =
          scope && kind == OutputResourceKind::METADATA &&
          scope->request.domain == KODI::WINDOWING::RuntimeOutputDomain::SDR &&
          expectedGeneration == 0 && !ownerResourceGeneration &&
          scope->presentationIdentity.output.surfaceEncoding == OutputSurfaceEncoding::SDR &&
          scope->presentationIdentity.output.primaries == OutputColorPrimaries::BT709 &&
          scope->presentationIdentity.output.transfer == OutputColorTransfer::SDR;
      const bool exactPreparedResource = scope && expectedGeneration != 0 &&
                                         ownerResourceGeneration &&
                                         *ownerResourceGeneration == expectedGeneration;
      if (!scope || (!nativeSdrWithoutImageDescription && !exactPreparedResource))
        return OutputOwnerBindingStatus::INVALID;
      if (kind == OutputResourceKind::GUI_COMPOSITE &&
          ownerInstanceIdentity != scope->runtimeCandidateOwner)
        return OutputOwnerBindingStatus::INVALID;
      ownerInstanceIdentity = scope->runtimeCandidateOwner;
    }
    else
    {
      if (!m_currentCommand->preparation)
        return OutputOwnerBindingStatus::INVALID;
      const auto& preparation = *m_currentCommand->preparation;
      const auto& candidateScope = m_currentCommand->candidatePreparationScope;
      if (kind == OutputResourceKind::METADATA)
      {
        const bool exactGamescopeWsiScope =
            !ownerResourceGeneration && candidateScope &&
            IsGamescopeWsiHdr10MetadataWithoutDescription(*candidateScope,
                                                           preparation.metadata);
        const bool noResource =
            (preparation.metadata.kind == OutputMetadataPreparationKind::NATIVE_SDR &&
             preparation.metadata.preparedResourceGeneration == 0 && !ownerResourceGeneration) ||
            exactGamescopeWsiScope;
        const bool exactNativeSdrScope =
            noResource && candidateScope && candidateScope->IsValid() &&
            candidateScope->imageDescriptionResourceGeneration == 0 &&
            candidateScope->desiredOutputState.encoding == OutputEncoding::SDR_BT709 &&
            candidateScope->desiredOutputState.mode == VideoOutputMode::SDR &&
            candidateScope->presentationIdentity.output.surfaceEncoding ==
                OutputSurfaceEncoding::SDR &&
            candidateScope->presentationIdentity.output.primaries == OutputColorPrimaries::BT709 &&
            candidateScope->presentationIdentity.output.transfer == OutputColorTransfer::SDR;
        const bool exactResource =
            preparation.metadata.kind == OutputMetadataPreparationKind::PREPARED_RESOURCE &&
            preparation.metadata.preparedResourceGeneration != 0 && ownerResourceGeneration &&
            *ownerResourceGeneration == preparation.metadata.preparedResourceGeneration;
        if (!noResource && !exactResource)
          return OutputOwnerBindingStatus::INVALID;
        if (m_currentCommand->candidatePreparationScope)
        {
          const auto& scope = *m_currentCommand->candidatePreparationScope;
          if (!scope.IsValid() ||
              (!exactNativeSdrScope && !exactGamescopeWsiScope &&
               (!exactResource || preparation.metadata.preparedResourceGeneration !=
                                      scope.imageDescriptionResourceGeneration ||
                ownerResourceGeneration != scope.imageDescriptionResourceGeneration)))
            return OutputOwnerBindingStatus::INVALID;
          // A candidate-scoped image-description publication names the exact physical
          // preparation resource used by this runtime candidate. Preserve that owner identity;
          // a matching generation number alone is not enough to transfer/retire it elsewhere.
          // Native SDR and exact Gamescope WSI HDR10 witnesses prove that no Kodi-owned
          // image-description resource exists. Retain the candidate owner as provenance
          // on the NOT_REQUIRED binding; never invent a resource token for either route.
          ownerInstanceIdentity = scope.runtimeCandidateOwner;
        }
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
        const bool exactDirectRuntimeGraph =
            preparation.gui.encoding == GuiCompositeEncoding::SDR_DIRECT && candidateScope &&
            candidateScope->IsValid() &&
            (preparation.gui.preparedResourceGeneration == 0 ||
             preparation.gui.preparedResourceGeneration == candidateScope->runtimeGeneration) &&
            candidateScope->desiredOutputState.encoding == OutputEncoding::SDR_BT709 &&
            candidateScope->desiredOutputState.mode == VideoOutputMode::SDR &&
            ownerResourceGeneration && *ownerResourceGeneration == candidateScope->runtimeGeneration &&
            ownerInstanceIdentity == candidateScope->runtimeCandidateOwner;
        if (!noResource && !exactResource && !exactDirectRuntimeGraph)
          return OutputOwnerBindingStatus::INVALID;
        if (kind == OutputResourceKind::GUI_COMPOSITE &&
            m_currentCommand->candidatePreparationScope)
        {
          const auto& scope = *m_currentCommand->candidatePreparationScope;
          if (!scope.IsValid() ||
              (!exactDirectRuntimeGraph &&
               (!exactResource || preparation.gui.preparedResourceGeneration !=
                                      scope.runtimeGeneration ||
                ownerResourceGeneration != scope.runtimeGeneration ||
                ownerInstanceIdentity != scope.runtimeCandidateOwner)))
            return OutputOwnerBindingStatus::INVALID;
          ownerInstanceIdentity = scope.runtimeCandidateOwner;
        }
      }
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

  m_ownerBindings.push_back({correlation, {}, kind, requirement,
                             ownerResourceGeneration, ownerInstanceIdentity,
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

OutputOwnerBindingStatus VideoOutputShadowObserver::ReconcileExternalOutputActivation(
    OutputTransitionCorrelation correlation,
    const CurrentOutputAuthorizationCommand& command,
    const ExternalOutputActivationEvidence& evidence)
{
  const auto& pending = m_coordinator.GetPending();
  const auto& active = m_coordinator.GetActive();
  if (!pending || !m_currentCommand || !command.IsTransportValid() || !command.preparation ||
      !HasSameQualifiedOutputCommand(command, *m_currentCommand) ||
      !m_currentCommand->preparation ||
      !HasSameOutputAdapterEnvironment(*command.preparation, *m_currentCommand->preparation) ||
      command.authorization.targetUse != m_currentCommand->authorization.targetUse ||
      command.qualificationGeneration != m_qualificationGeneration ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation ||
      !HasSameQualifiedPhysicalAuthorization(pending->authorization, command.authorization) ||
      pending->authorization.targetUse != command.authorization.targetUse ||
      command.authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      command.candidatePreparationScope || command.runtimeOutputCandidateScope ||
      command.runtimeOutputContracts || m_coordinator.HasPreparedActivation())
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  const auto& preparation = *command.preparation;
  if (!evidence.surfaceOwner.IsValid() || evidence.surfaceGeneration == 0 ||
      pending->contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
      !HasSamePhysicalOutputSurfaceContract(evidence.surface, pending->contracts.surface) ||
      evidence.metadataGeneration != preparation.metadata.preparedResourceGeneration ||
      (evidence.metadataGeneration == 0 &&
       preparation.metadata.kind != OutputMetadataPreparationKind::NATIVE_SDR) ||
      (evidence.metadataGeneration != 0 &&
       preparation.metadata.kind != OutputMetadataPreparationKind::PREPARED_RESOURCE) ||
      (evidence.gui ? (!evidence.gui->IsValid() ||
                       evidence.gui->generation != preparation.gui.preparedResourceGeneration ||
                       evidence.gui->ownerInstanceIdentity.IsValid())
                    : (preparation.gui.encoding != GuiCompositeEncoding::SDR_DIRECT ||
                       preparation.gui.preparedResourceGeneration != 0)))
    return OutputOwnerBindingStatus::INVALID;

  const bool surfaceRequired = RequiresCoordinatorDestructiveSurfaceActivation(correlation);
  if (active)
  {
    // Do not adopt a native runtime or infer physical replacement from semantic equality.
    if (!active->resources.runtimeOutputTarget ||
        active->resources.runtimeOutputTarget->state != OutputResourceRequirementState::NOT_REQUIRED)
      return OutputOwnerBindingStatus::CONFLICT;
    const auto bindings = OwnerBindingsFor(active->ownerIdentity);
    const auto surface = std::find_if(bindings.begin(), bindings.end(), [&](const auto& b)
    {
      return b.kind == OutputResourceKind::SURFACE &&
             (b.lifecycle == OutputOwnerBindingLifecycle::ACTIVE ||
              (CoordinatorPreviousSurfaceDestroyed(correlation) &&
               b.lifecycle == OutputOwnerBindingLifecycle::TERMINAL));
    });
    if (surface == bindings.end() || surface->ownerInstanceIdentity != evidence.surfaceOwner ||
        !surface->ownerResourceGeneration ||
        (surfaceRequired ? (*surface->ownerResourceGeneration != evidence.destroyedSurfaceGeneration ||
                            *surface->ownerResourceGeneration == evidence.surfaceGeneration)
                         : *surface->ownerResourceGeneration != evidence.surfaceGeneration))
      return OutputOwnerBindingStatus::CONFLICT;
    const auto changes = ClassifyVideoOutputContractChange(active->contracts, pending->contracts);
    if (changes.gui == OutputContractAction::NONE)
    {
      // An unchanged semantic G is transferable only if its physical resource survives.
      const auto gui = std::find_if(bindings.begin(), bindings.end(), [](const auto& b)
      {
        return b.kind == OutputResourceKind::GUI_COMPOSITE &&
               b.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
      });
      if (evidence.gui ? (gui == bindings.end() ||
                          gui->ownerResourceGeneration != evidence.gui->generation ||
                          gui->ownerInstanceIdentity.has_value())
                       : active->resources.gui.HasToken())
        return OutputOwnerBindingStatus::CONFLICT;
    }
  }

  if (pending->state != PendingOutputState::REQUESTED &&
      pending->state != PendingOutputState::READY &&
      pending->state != PendingOutputState::PREVIOUS_SURFACE_DESTROYED)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  // Existing metadata/G producer publications remain authoritative. Register the actual
  // external EGL lifetime independently, and explicitly attest absence of a runtime pool.
  if (pending->state == PendingOutputState::REQUESTED)
  {
    const auto acceptable = [](OutputOwnerBindingStatus status)
    {
      return status == OutputOwnerBindingStatus::BOUND || status == OutputOwnerBindingStatus::DUPLICATE ||
             status == OutputOwnerBindingStatus::NOT_REQUIRED ||
             status == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET ||
             status == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
    };
    const auto metadata = evidence.metadataGeneration != 0
                              ? std::optional<uint64_t>{evidence.metadataGeneration} : std::nullopt;
    const auto report = [&](OutputResourceKind kind, std::optional<uint64_t> generation)
    {
      const auto* terminal = FindOwnerBinding(correlation, kind, OutputOwnerBindingLifecycle::TERMINAL);
      if (!generation && terminal && terminal->requirement.state == OutputResourceRequirementState::NOT_REQUIRED)
        return OutputOwnerBindingStatus::NOT_REQUIRED;
      return kind == OutputResourceKind::METADATA ? ReportMetadataOwnerReady(correlation, metadata)
                                                   : ReportGuiOwnerReady(correlation, evidence.gui);
    };
    if (!acceptable(report(OutputResourceKind::METADATA, metadata)) ||
        !acceptable(report(OutputResourceKind::GUI_COMPOSITE,
                           evidence.gui ? std::optional<uint64_t>{evidence.gui->generation} : std::nullopt)))
      return OutputOwnerBindingStatus::CONFLICT;

    if (surfaceRequired && !FindOwnerBinding(correlation, OutputResourceKind::SURFACE,
                                             OutputOwnerBindingLifecycle::PREPARED))
    {
      const auto token = m_coordinator.AllocateResourceToken();
      if (!token)
        return OutputOwnerBindingStatus::TOKEN_EXHAUSTED;
      m_ownerBindings.push_back({correlation, {}, OutputResourceKind::SURFACE,
                                 OutputResourceRequirement::Ready(*token), evidence.surfaceGeneration,
                                 evidence.surfaceOwner, evidence.surfaceOwner,
                                 OutputOwnerBindingLifecycle::PREPARED});
      BumpOwnerBindingRevision();
    }
    if (!pending->preparedResources.runtimeOutputTarget)
    {
      const auto requirement = OutputResourceRequirement::NotRequired();
      if (m_coordinator.BindRuntimeOutputTarget(correlation.transitionGeneration, requirement).code !=
          OutputCoordinatorResultCode::READY)
        return OutputOwnerBindingStatus::INVALID;
      m_ownerBindings.push_back({correlation, {}, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                 requirement, std::nullopt, std::nullopt, std::nullopt,
                                 OutputOwnerBindingLifecycle::TERMINAL});
      BumpOwnerBindingRevision();
    }
    const auto ready = TryMarkCoordinatorReady();
    if (ready != OutputOwnerBindingStatus::BOUND)
      return ready;
  }

  if (!pending->preparedResources.runtimeOutputTarget ||
      pending->preparedResources.runtimeOutputTarget->state != OutputResourceRequirementState::NOT_REQUIRED)
    return OutputOwnerBindingStatus::CONFLICT;

  std::optional<OutputResourceToken> surfaceToken;
  std::optional<uint64_t> attempt;
  if (surfaceRequired)
  {
    const auto* binding = FindOwnerBinding(correlation, OutputResourceKind::SURFACE,
                                           OutputOwnerBindingLifecycle::PREPARED);
    if (!binding || binding->ownerResourceGeneration != evidence.surfaceGeneration ||
        binding->ownerInstanceIdentity != evidence.surfaceOwner || !binding->requirement.HasToken())
      return OutputOwnerBindingStatus::CONFLICT;
    surfaceToken = binding->requirement.token;
    if (!CoordinatorPreviousSurfaceDestroyed(correlation))
    {
      const auto begun = BeginCoordinatorDestructiveActivation(correlation);
      if (begun.code != OutputCoordinatorResultCode::DESTRUCTIVE_ACTIVATION_STARTED ||
          !begun.activationAttemptGeneration)
        return OutputOwnerBindingStatus::INVALID;
      attempt = begun.activationAttemptGeneration;
      const auto disposition = active ? PreviousSurfaceDisposition::DESTROYED
                                      : PreviousSurfaceDisposition::NOT_PRESENT;
      if (RecordCoordinatorSurfaceDisposition(correlation, *attempt, disposition).code !=
          OutputCoordinatorResultCode::PREVIOUS_SURFACE_DESTROYED)
      {
        static_cast<void>(AbortCoordinatorDestructiveActivationBeforeDisposition(correlation, *attempt));
        return OutputOwnerBindingStatus::INVALID;
      }
    }
    else
      attempt = CoordinatorDestructiveActivationAttempt(correlation);
  }

  OutputCoordinatorActivationTicket activation;
  if (PrepareCoordinatorActivation(correlation, surfaceToken, attempt, activation).code !=
      OutputCoordinatorResultCode::ACTIVATION_PREPARED)
    return OutputOwnerBindingStatus::INVALID;
  OutputOwnerBindingPromotionTicket promotion;
  const auto status = PrepareOwnerBindingPromotion(correlation, activation, promotion);
  if (status != OutputOwnerBindingStatus::BOUND || !IsOwnerBindingPromotionCurrent(promotion))
  {
    CancelCoordinatorActivation(activation);
    return status == OutputOwnerBindingStatus::BOUND ? OutputOwnerBindingStatus::STALE_TRANSITION : status;
  }
  CommitCoordinatorActivation(activation);
  CommitOwnerBindingPromotion(promotion);
  return OutputOwnerBindingStatus::BOUND;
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

  const auto correlation = m_coordinator.Correlate(pending->transitionGeneration);
  if (!correlation)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  const auto resourceName = [](int kind) noexcept -> const char*
  {
    switch (static_cast<OutputResourceKind>(kind))
    {
      case OutputResourceKind::SURFACE: return "SURFACE";
      case OutputResourceKind::METADATA: return "METADATA";
      case OutputResourceKind::RENDER_TARGET: return "RENDER_TARGET";
      case OutputResourceKind::RUNTIME_OUTPUT_TARGET: return "RUNTIME_OUTPUT_TARGET";
      case OutputResourceKind::GUI_COMPOSITE: return "GUI_COMPOSITE";
    }
    return "NONE";
  };
  const auto reportReadiness = [&](const char* state, int missingKind,
                                   OutputOwnerBindingStatus status, int coordinatorCode = -1)
  {
    if (pending->contracts.participants != OutputParticipantComposition::VIDEO_GUI)
      return;
    const std::array<uint64_t, 6> key{
        correlation->coordinatorLifetimeIdentity.value,
        correlation->transitionGeneration,
        static_cast<uint64_t>(pending->state), m_ownerBindingRevision,
        static_cast<uint64_t>(missingKind + 1), static_cast<uint64_t>(status)};
    if (m_lastCoordinatorReadinessDiagnosticKeyValid &&
        key == m_lastCoordinatorReadinessDiagnosticKey)
      return;
    m_lastCoordinatorReadinessDiagnosticKey = key;
    m_lastCoordinatorReadinessDiagnosticKeyValid = true;
    KODI_VIDEO_DIAGNOSTIC_LOG_CATEGORY(
        KODI::UTILS::VideoDiagnosticCategory::OUTPUT, LOGINFO,
        "OUTPUT-TRANSITION-OWNER-READINESS state={} missing={} status={} correlation={}:{} "
        "pendingState={} bindingRevision={} activeOwner={} participants={} "
        "coordinatorCode={}",
        state, resourceName(missingKind), static_cast<int>(status),
        correlation->coordinatorLifetimeIdentity.value, correlation->transitionGeneration,
        static_cast<int>(pending->state), m_ownerBindingRevision,
        m_coordinator.GetActive() ? m_coordinator.GetActive()->ownerIdentity.value : 0,
        static_cast<int>(pending->contracts.participants), coordinatorCode);
  };

  const auto changes = m_coordinator.GetActive()
                           ? ClassifyVideoOutputContractChange(m_coordinator.GetActive()->contracts,
                                                               pending->contracts)
                           : VideoOutputContractChangePlan{OutputContractAction::TRANSITION_SURFACE,
                                                           OutputContractAction::UPDATE_IMAGE_DESCRIPTION,
                                                           OutputContractAction::REBUILD_RENDER_TARGET,
                                                           OutputContractAction::UPDATE_GUI_COMPOSITE};
  const auto metadataAction = RequiresMetadataOwnerReplacement(changes, *pending)
                                  ? OutputContractAction::UPDATE_IMAGE_DESCRIPTION
                                  : OutputContractAction::NONE;
  const auto guiAction = RequiresGuiCompositeOwnerReplacement(changes, *pending)
                             ? OutputContractAction::UPDATE_GUI_COMPOSITE
                             : OutputContractAction::NONE;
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
  const auto metadataStatus =
      applyBinding(metadataAction, OutputResourceKind::METADATA, resources.metadata);
  if (metadataStatus != OutputOwnerBindingStatus::BOUND)
  {
    reportReadiness("WAITING", static_cast<int>(OutputResourceKind::METADATA), metadataStatus);
    return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
  }
  const auto guiStatus = applyBinding(guiAction, OutputResourceKind::GUI_COMPOSITE, resources.gui);
  if (guiStatus != OutputOwnerBindingStatus::BOUND)
  {
    reportReadiness("WAITING", static_cast<int>(OutputResourceKind::GUI_COMPOSITE), guiStatus);
    return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
  }
  // Exact frame-T qualification is carried by the target contract/preparation authority. It is
  // not a persistent runtime output-pool owner and therefore has no coordinator resource token.
  resources.target = OutputResourceRequirement::NotRequired();
  const auto* runtimeTarget = FindOwnerBinding(
      *correlation, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
      OutputOwnerBindingLifecycle::PREPARED);
  if (!runtimeTarget)
  {
    const auto* external = FindOwnerBinding(*correlation, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                            OutputOwnerBindingLifecycle::TERMINAL);
    if (external && external->requirement.state == OutputResourceRequirementState::NOT_REQUIRED)
      runtimeTarget = external;
  }
  if (!runtimeTarget)
  {
    reportReadiness("WAITING", static_cast<int>(OutputResourceKind::RUNTIME_OUTPUT_TARGET),
                    OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET);
    return OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET;
  }
  resources.runtimeOutputTarget = runtimeTarget->requirement;
  if (changes.surface != OutputContractAction::NONE)
  {
    const auto* surface = FindOwnerBinding(*correlation, OutputResourceKind::SURFACE,
                                           OutputOwnerBindingLifecycle::PREPARED);
    if (!surface)
    {
      reportReadiness("WAITING", static_cast<int>(OutputResourceKind::SURFACE),
                      OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE);
      return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
    }
  }

  if (pending->state == PendingOutputState::READY)
  {
    reportReadiness("READY", -1, OutputOwnerBindingStatus::BOUND);
    return OutputOwnerBindingStatus::BOUND;
  }

  if (pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED &&
      pending->destructiveActivation &&
      pending->destructiveActivation->generation != 0)
  {
    const auto result = m_coordinator.ReplaceCancelledRuntimeCandidate(
        pending->transitionGeneration,
        pending->destructiveActivation->generation, resources);
    const auto status = result.code == OutputCoordinatorResultCode::READY
                            ? OutputOwnerBindingStatus::BOUND
                            : OutputOwnerBindingStatus::INVALID;
    reportReadiness(status == OutputOwnerBindingStatus::BOUND ? "READY" : "REJECTED", -1,
                    status, static_cast<int>(result.code));
    return status;
  }

  const auto result = m_coordinator.MarkReady(pending->transitionGeneration, resources);
  const auto status = result.code == OutputCoordinatorResultCode::READY
                          ? OutputOwnerBindingStatus::BOUND
                          : OutputOwnerBindingStatus::INVALID;
  reportReadiness(status == OutputOwnerBindingStatus::BOUND ? "READY" : "REJECTED", -1,
                  status, static_cast<int>(result.code));
  return status;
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

bool VideoOutputShadowObserver::RequiresMetadataOwnerReplacement(
    const VideoOutputContractChangePlan& changes,
    const PendingOutputRecord& pending) const noexcept
{
  if (changes.metadata != OutputContractAction::NONE)
    return true;

  const auto correlation = m_coordinator.Correlate(pending.transitionGeneration);
  if (!correlation || !m_currentCommand || !m_currentCommand->preparation ||
      !m_currentCommand->IsTransportValid() ||
      m_currentCommand->qualificationGeneration != m_qualificationGeneration)
    return true;

  const auto& preparation = m_currentCommand->preparation->metadata;
  const bool desiredHasResource =
      preparation.kind == OutputMetadataPreparationKind::PREPARED_RESOURCE &&
      preparation.preparedResourceGeneration != 0;
  const bool desiredHasNoResource =
      (preparation.kind == OutputMetadataPreparationKind::NATIVE_SDR &&
       preparation.preparedResourceGeneration == 0) ||
      (m_currentCommand->candidatePreparationScope &&
       IsGamescopeWsiHdr10MetadataWithoutDescription(
           *m_currentCommand->candidatePreparationScope, preparation));
  if (!desiredHasResource && !desiredHasNoResource)
    return true;

  const auto& active = m_coordinator.GetActive();
  if (!active)
    return true;

  const bool activeHasResource = active->resources.metadata.state ==
                                 OutputResourceRequirementState::READY;
  const bool activeHasNoResource = active->resources.metadata.state ==
                                   OutputResourceRequirementState::NOT_REQUIRED;
  if (activeHasNoResource)
    return desiredHasResource;
  if (!activeHasResource)
    return true;

  const auto bindingIt = std::find_if(m_ownerBindings.rbegin(), m_ownerBindings.rend(),
                                      [&](const auto& binding)
  {
    return binding.currentOwner == active->ownerIdentity &&
           binding.kind == OutputResourceKind::METADATA &&
           binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
  });
  if (bindingIt == m_ownerBindings.rend() || !bindingIt->requirement.IsWellFormed())
    return true;
  const auto& activeBinding = *bindingIt;
  const auto& activeRequirement = active->resources.metadata;
  if (!activeRequirement.IsWellFormed() ||
      activeBinding.requirement.state != activeRequirement.state ||
      activeBinding.requirement.token != activeRequirement.token)
    return true;

  if (!activeBinding.ownerResourceGeneration)
    return true;

  // A surface transition can invalidate an otherwise semantically identical native description.
  if (changes.surface != OutputContractAction::NONE &&
      (desiredHasResource || activeHasResource))
    return true;

  if (desiredHasNoResource)
    return true;

  // Runtime-scoped image-description resource generations are allocated per runtime owner, so
  // equal generations from two different runtime candidates are not the same physical resource.
  // A successor candidate's description always replaces the predecessor runtime's description.
  if (activeBinding.ownerInstanceIdentity && m_currentCommand->candidatePreparationScope &&
      m_currentCommand->candidatePreparationScope->runtimeCandidateOwner !=
          *activeBinding.ownerInstanceIdentity)
    return true;

  // A promoted image-description is transferable only when the exact external physical
  // preparation generation survives; semantic metadata equality alone is insufficient.
  return !activeHasResource ||
         activeBinding.ownerResourceGeneration != preparation.preparedResourceGeneration;
}

bool VideoOutputShadowObserver::RequiresGuiCompositeOwnerReplacement(
    const VideoOutputContractChangePlan& changes,
    const PendingOutputRecord& pending) const noexcept
{
  if (changes.gui != OutputContractAction::NONE)
    return true;
  if (!m_coordinator.Correlate(pending.transitionGeneration))
    return true;

  // Candidate Vulkan runtimes own distinct composition graphs even when the GUI color contract
  // compares equal. Semantic equality cannot transfer a runtime-scoped physical G binding.
  // External GUI resources retain the existing semantic/equivalent-owner transfer behavior.
  if (!m_currentCommand || !m_currentCommand->IsTransportValid() ||
      m_currentCommand->qualificationGeneration != m_qualificationGeneration)
    return false;

  std::optional<uint64_t> candidateGeneration;
  std::optional<OutputOwnerInstanceIdentity> candidateOwner;
  if (m_currentCommand->runtimeOutputCandidateScope)
  {
    const auto& scope = *m_currentCommand->runtimeOutputCandidateScope;
    candidateGeneration = scope.runtimeGeneration;
    candidateOwner = scope.runtimeCandidateOwner;
  }
  else if (m_currentCommand->candidatePreparationScope)
  {
    const auto& scope = *m_currentCommand->candidatePreparationScope;
    candidateGeneration = scope.runtimeGeneration;
    candidateOwner = scope.runtimeCandidateOwner;
  }
  else
    return false;

  const auto& active = m_coordinator.GetActive();
  if (!active || !active->resources.gui.IsWellFormed() ||
      active->resources.gui.state != OutputResourceRequirementState::READY ||
      !active->resources.gui.HasToken())
    return true;

  const auto binding = std::find_if(m_ownerBindings.rbegin(), m_ownerBindings.rend(),
                                    [&](const auto& candidate)
  {
    return candidate.currentOwner == active->ownerIdentity &&
           candidate.kind == OutputResourceKind::GUI_COMPOSITE &&
           candidate.lifecycle == OutputOwnerBindingLifecycle::ACTIVE &&
           candidate.requirement.state == OutputResourceRequirementState::READY &&
           candidate.requirement.token == active->resources.gui.token;
  });
  return binding == m_ownerBindings.rend() ||
         binding->ownerResourceGeneration != candidateGeneration ||
         binding->ownerInstanceIdentity != candidateOwner;
}

bool VideoOutputShadowObserver::RetainedRuntimeMetadataMatchesActive(
    const OutputImageDescriptionPreparation& requested) const noexcept
{
  const auto* active = m_coordinator.GetDrawableActive();
  const auto& retained = requested.retainedRuntimeMetadata;
  if (!active || !retained || !retained->IsValid() || m_coordinator.GetPending() ||
      !active->transitionProvenance || active->transitionProvenance != retained->correlation ||
      m_coordinator.Correlate(active->transitionGeneration) != retained->correlation ||
      !active->resources.metadata.HasToken() || active->resources.metadata.token != retained->token ||
      requested.kind != OutputMetadataPreparationKind::PREPARED_RESOURCE ||
      requested.encoding != OutputSurfaceEncoding::PQ || !requested.preparedResourceGeneration)
    return false;
  return std::count_if(m_ownerBindings.begin(), m_ownerBindings.end(), [&](const auto& binding)
  {
    return binding.kind == OutputResourceKind::METADATA &&
           binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE &&
           binding.currentOwner == active->ownerIdentity && binding.correlation == retained->correlation &&
           binding.ownerInstanceIdentity == retained->owner &&
           binding.creationOwnerInstanceIdentity == retained->owner &&
           binding.requirement == active->resources.metadata &&
           binding.ownerResourceGeneration == requested.preparedResourceGeneration;
  }) == 1;
}

std::optional<OutputImageDescriptionPreparationPublication>
VideoOutputShadowObserver::ObserveRetainedPqTimelineMetadata(
    const CurrentOutputAuthorizationCommand& command,
    const VideoPresentationWorkTicket& ticket,
    const PresentationTargetUseCorrelation& exactActiveTarget) const
{
  const auto* active = m_coordinator.GetDrawableActive();
  const auto& auth = command.authorization;
  if (!active || m_coordinator.GetPending() ||
      !auth.IsValid() || auth.owner != OutputAuthorizationOwner::PRESENTATION ||
      !ticket.IsValid() || ticket.source != auth.identity || ticket.handle != auth.handle ||
      ticket.presentationTargetGeneration != exactActiveTarget.targetGeneration.value ||
      ticket.presentationTargetIdentity != exactActiveTarget.targetIdentity ||
      active->targetUse != exactActiveTarget || (auth.targetUse && auth.targetUse != exactActiveTarget) ||
      command.candidatePreparationScope || command.candidateFrameAuthorization ||
      active->authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      auth.rendererGeneration != active->authorization.rendererGeneration ||
      auth.displayGeneration != active->authorization.displayGeneration ||
      auth.settingsGeneration != active->authorization.settingsGeneration ||
      command.policy.desiredOutput.encoding != OutputEncoding::PQ_BT2020 ||
      command.policy.desiredOutput.mode != VideoOutputMode::HDR_PQ ||
      active->contracts.surface.encoding != OutputSurfaceEncoding::PQ ||
      active->contracts.gui.encoding != GuiCompositeEncoding::SDR_IN_PQ ||
      active->contracts.participants != OutputParticipantComposition::VIDEO_GUI ||
      !active->contracts.videoRenderTargetRequired ||
      active->contracts.executionContextGeneration != ticket.executionContextGeneration ||
      !active->resources.runtimeOutputTarget || !active->resources.runtimeOutputTarget->HasToken() ||
      !active->transitionProvenance)
    return std::nullopt;

  // The invalidation witness authorizes the initial collector seed only. Once
  // the equivalent command rebinds ACTIVE, the witness is consumed. Further
  // ordinary requests must validate the retained resource against the committed
  // command rather than require a second invalidation witness.
  const bool timelineRebind = NeedsTimelineRebindWitness();
  if (timelineRebind)
  {
    if (auth.identity.timelineGeneration <= active->authorization.identity.timelineGeneration ||
        m_timelineRequalification->coordinator.coordinatorLifetimeIdentity !=
            m_coordinator.LifetimeIdentity() ||
        m_timelineRequalification->active !=
            CurrentOutputInvalidationProvenance::Capture(m_coordinator).active)
      return std::nullopt;
  }
  else
  {
    // This is not a second rebind path. Only the already-committed, tagged
    // resource may qualify, and only within its requalified source lifetime.
    // A competing invalidation or a changed complete output tuple must not
    // borrow the old description.
    if (m_requiresRequalification || !m_currentCommand || !m_authorization ||
        !command.preparation || !m_currentCommand->preparation ||
        !command.preparation->metadata.retainedRuntimeMetadata ||
        command.preparation->metadata.retainedRuntimeMetadata !=
            m_currentCommand->preparation->metadata.retainedRuntimeMetadata ||
        command.preparation->metadata.preparedResourceGeneration !=
            m_currentCommand->preparation->metadata.preparedResourceGeneration ||
        !HasSameQualifiedPhysicalAuthorization(*m_authorization, active->authorization) ||
        !HasSameQualifiedPhysicalAuthorization(m_currentCommand->authorization,
                                               active->authorization) ||
        (m_currentCommand->authorization.targetUse &&
         m_currentCommand->authorization.targetUse != exactActiveTarget) ||
        auth.identity.epoch != active->authorization.identity.epoch ||
        auth.identity.timelineGeneration != active->authorization.identity.timelineGeneration ||
        auth.identity.sequence < active->authorization.identity.sequence ||
        !RetainedRuntimeMetadataMatchesActive(command.preparation->metadata))
      return std::nullopt;

    const auto built = BuildVideoOutputContracts(command.policy, *command.preparation);
    if (!built.IsValid() || !HasSameVideoOutputContracts(built.contracts, active->contracts))
      return std::nullopt;
  }

  const auto description = BuildOutputImageDescriptionPreparationContract(
      command.policy.desiredOutput, active->contracts.surface.range);
  if (!description || !HasSameOutputImageDescriptionContract(*description, active->contracts.metadata))
    return std::nullopt;

  const OutputOwnerInstanceIdentity owner{ticket.runtimeOwnerIdentity};
  const auto ownsRuntime = std::count_if(m_ownerBindings.begin(), m_ownerBindings.end(),
      [&](const auto& binding)
  {
    return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
           binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE &&
           binding.currentOwner == active->ownerIdentity &&
           binding.ownerInstanceIdentity == owner && binding.creationOwnerInstanceIdentity == owner &&
           binding.requirement == *active->resources.runtimeOutputTarget &&
           (!binding.ownerResourceGeneration || binding.ownerResourceGeneration == ticket.runtimeGeneration);
  });
  if (ownsRuntime != 1)
    return std::nullopt;

  for (const auto& binding : m_ownerBindings)
  {
    if (binding.kind != OutputResourceKind::METADATA ||
        binding.lifecycle != OutputOwnerBindingLifecycle::ACTIVE ||
        binding.currentOwner != active->ownerIdentity || binding.ownerInstanceIdentity != owner ||
        !binding.ownerResourceGeneration || !binding.requirement.HasToken())
      continue;
    const RetainedRuntimeMetadataIdentity identity{owner, *active->transitionProvenance,
                                                   *binding.requirement.token};
    const OutputImageDescriptionPreparation preparation{
        1, description->encoding, description->primaries, description->transfer, description->range,
        OutputPreparationSupport::SUPPORTED, OutputPreparationSupport::UNSUPPORTED,
        *binding.ownerResourceGeneration, OutputMetadataPreparationKind::PREPARED_RESOURCE, identity};
    if (RetainedRuntimeMetadataMatchesActive(preparation))
      return OutputImageDescriptionPreparationPublication{
          0, OutputPreparationAvailability::AVAILABLE, preparation.encoding, preparation.primaries,
          preparation.transfer, preparation.range, preparation.staticMetadata, preparation.nativeHlg,
          preparation.preparedResourceGeneration, preparation.kind, identity};
  }
  return std::nullopt;
}

bool VideoOutputShadowObserver::HasActiveRuntimeMetadataFor(
    const CurrentOutputAuthorizationCommand& command,
    const OutputImageDescriptionContract& description) const noexcept
{
  const auto* active = m_coordinator.GetDrawableActive();
  const auto activeCorrelation = active ? m_coordinator.Correlate(active->transitionGeneration)
                                       : std::nullopt;
  if (!active || !active->transitionProvenance || !m_authorization || !m_currentCommand ||
      !activeCorrelation || activeCorrelation != active->transitionProvenance ||
      m_requiresRequalification || m_coordinator.GetPending() ||
      !active->targetUse || command.authorization.targetUse != active->targetUse ||
      m_currentCommand->authorization.targetUse != active->targetUse ||
      !HasSameQualifiedPhysicalAuthorization(command.authorization, *m_authorization) ||
      !HasSameQualifiedPhysicalAuthorization(command.authorization,
                                             m_currentCommand->authorization) ||
      command.mailboxGeneration != m_currentCommand->mailboxGeneration ||
      command.qualificationGeneration != m_currentCommand->qualificationGeneration ||
      !HasSameOutputImageDescriptionContract(active->contracts.metadata, description))
    return false;

  if (command.preparation && m_currentCommand->preparation &&
      command.preparation->metadata.retainedRuntimeMetadata &&
      command.preparation->metadata.retainedRuntimeMetadata ==
          m_currentCommand->preparation->metadata.retainedRuntimeMetadata)
    return RetainedRuntimeMetadataMatchesActive(command.preparation->metadata);

  const auto binding = std::find_if(
      m_ownerBindings.rbegin(), m_ownerBindings.rend(),
      [active, &activeCorrelation](const auto& candidate)
      {
        return candidate.kind == OutputResourceKind::METADATA &&
               candidate.lifecycle == OutputOwnerBindingLifecycle::ACTIVE &&
               candidate.currentOwner == active->ownerIdentity &&
               candidate.correlation == activeCorrelation &&
               candidate.ownerInstanceIdentity &&
               candidate.creationOwnerInstanceIdentity == candidate.ownerInstanceIdentity &&
               candidate.ownerResourceGeneration &&
               candidate.requirement.HasToken() &&
               candidate.requirement.state == OutputResourceRequirementState::READY &&
               candidate.requirement == active->resources.metadata &&
               candidate.requirement.token == active->resources.metadata.token;
      });
  if (binding == m_ownerBindings.rend())
    return false;

  // The metadata token and its creation owner are distinct from the output contract and the
  // coordinator's opaque active-owner token. Reuse is valid only when the current command still
  // names the exact runtime/target scope that created the active physical description.
  if (command.candidatePreparationScope)
  {
    const auto& scope = *command.candidatePreparationScope;
    return scope.IsValid() && scope.presentationGeneration == active->targetUse->targetGeneration &&
           scope.presentationIdentity == active->targetUse->targetIdentity &&
           scope.runtimeCandidateOwner == *binding->ownerInstanceIdentity &&
           scope.imageDescriptionResourceGeneration == *binding->ownerResourceGeneration &&
           scope.rendererGeneration == command.authorization.rendererGeneration &&
           scope.displayGeneration == command.authorization.displayGeneration &&
           scope.settingsGeneration == command.authorization.settingsGeneration &&
           HasSameQualifiedPhysicalOutput(scope.desiredOutputState, command.policy.desiredOutput);
  }
  if (command.runtimeOutputCandidateScope)
  {
    const auto& scope = *command.runtimeOutputCandidateScope;
    return scope.IsValid() && scope.presentationGeneration == active->targetUse->targetGeneration &&
           scope.presentationIdentity == active->targetUse->targetIdentity &&
           scope.runtimeCandidateOwner == *binding->ownerInstanceIdentity &&
           scope.imageDescriptionResourceGeneration == *binding->ownerResourceGeneration &&
           command.authorization.runtimeOutputRequest &&
           scope.request == *command.authorization.runtimeOutputRequest;
  }
  return false;
}

bool VideoOutputShadowObserver::MetadataPhysicalPreparationMatchesActive(
    const OutputImageDescriptionPreparation& requested) const noexcept
{
  const auto& active = m_coordinator.GetActive();
  if (!active || !active->resources.metadata.IsWellFormed())
    return false;

  if (requested.retainedRuntimeMetadata)
    return RetainedRuntimeMetadataMatchesActive(requested);

  const bool requestedResource =
      requested.kind == OutputMetadataPreparationKind::PREPARED_RESOURCE &&
      requested.preparedResourceGeneration != 0;
  const bool requestedNoResource =
      (requested.kind == OutputMetadataPreparationKind::NATIVE_SDR &&
       requested.preparedResourceGeneration == 0) ||
      (m_currentCommand && m_currentCommand->candidatePreparationScope &&
       IsGamescopeWsiHdr10MetadataWithoutDescription(
           *m_currentCommand->candidatePreparationScope, requested));
  if (!requestedResource && !requestedNoResource)
    return false;

  if (active->resources.metadata.state == OutputResourceRequirementState::NOT_REQUIRED)
    return requestedNoResource;
  if (active->resources.metadata.state != OutputResourceRequirementState::READY ||
      !requestedResource)
    return false;

  const auto binding = std::find_if(m_ownerBindings.rbegin(), m_ownerBindings.rend(),
                                    [&](const auto& candidate)
  {
    return candidate.currentOwner == active->ownerIdentity &&
           candidate.kind == OutputResourceKind::METADATA &&
           candidate.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
  });
  return binding != m_ownerBindings.rend() && binding->requirement.IsWellFormed() &&
         binding->requirement.state == OutputResourceRequirementState::READY &&
         binding->requirement.token == active->resources.metadata.token &&
         binding->ownerResourceGeneration == requested.preparedResourceGeneration &&
         !binding->ownerInstanceIdentity;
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

std::vector<OutputOwnerResourceBinding> VideoOutputShadowObserver::OwnerBindingsFor(
    OutputActiveOwnerIdentity ownerIdentity) const
{
  std::vector<OutputOwnerResourceBinding> bindings;
  if (!ownerIdentity.IsValid())
    return bindings;
  for (const auto& binding : m_ownerBindings)
  {
    if (binding.currentOwner == ownerIdentity)
      bindings.emplace_back(binding);
  }
  return bindings;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::CancelAbandonedGuiCandidateBinding(
    OutputTransitionCorrelation correlation,
    OutputOwnerInstanceIdentity owner,
    GuiCompositeResourceIdentity resource,
    OutputResourceToken token) noexcept
{
  if (!correlation.IsValid() || !owner.IsValid() || !resource.IsValid() ||
      resource.ownerInstanceIdentity != owner || !token.IsValid())
    return OutputOwnerBindingStatus::INVALID;

  auto match = m_ownerBindings.end();
  for (auto it = m_ownerBindings.begin(); it != m_ownerBindings.end(); ++it)
  {
    if (it->correlation != correlation ||
        it->kind != OutputResourceKind::GUI_COMPOSITE ||
        it->requirement.token != token)
      continue;
    if (match != m_ownerBindings.end())
      return OutputOwnerBindingStatus::CONFLICT;
    match = it;
  }
  if (match == m_ownerBindings.end())
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  if (match->lifecycle != OutputOwnerBindingLifecycle::PENDING ||
      match->currentOwner.IsValid() ||
      match->ownerInstanceIdentity != owner ||
      match->creationOwnerInstanceIdentity != owner ||
      match->ownerResourceGeneration != resource.generation ||
      !match->requirement.HasToken())
    return OutputOwnerBindingStatus::INVALID;

  // Never cancel a GUI resource still referenced by a current output owner,
  // pending preparation or physical retirement obligation. The coordinator's
  // DiscardPreparedRuntimeCandidate clears the pending prepared resources; it
  // does not by itself complete this separately published GUI token.
  const auto& active = m_coordinator.GetActive();
  const auto& pending = m_coordinator.GetPending();
  if ((active && active->resources.gui.token == token) ||
      (pending && pending->preparedResources.gui.token == token))
    return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
  for (const auto& retiring : m_coordinator.GetRetiring())
  {
    if (retiring.gui.token == token)
      return OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE;
  }

  match->lifecycle = OutputOwnerBindingLifecycle::TERMINAL;
  BumpOwnerBindingRevision();
  TryCompletePresentedGuiSdrPending();
  return OutputOwnerBindingStatus::BOUND;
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
  std::vector<size_t> transfer;
  bool foundRequired{false};
  try
  {
  for (const auto& record : m_coordinator.GetRetiring())
  {
    for (size_t i = 0; i < m_ownerBindings.size(); ++i)
    {
      const auto& binding = m_ownerBindings[i];
      if (!record.ownerIdentity.IsValid() || binding.currentOwner != record.ownerIdentity ||
          binding.lifecycle != OutputOwnerBindingLifecycle::ACTIVE ||
          !binding.requirement.HasToken())
        continue;
      const RetiringOutputResource* resource = nullptr;
      switch (binding.kind)
      {
        case OutputResourceKind::SURFACE: resource = &record.surface; break;
        case OutputResourceKind::METADATA: resource = &record.metadata; break;
        case OutputResourceKind::RENDER_TARGET: resource = &record.target; break;
        case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
          resource = &record.runtimeOutputTarget;
          break;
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
      case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
        if (active->resources.runtimeOutputTarget &&
            active->resources.runtimeOutputTarget->HasToken())
          activeToken = &active->resources.runtimeOutputTarget->token;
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

  for (const auto kind : {OutputResourceKind::SURFACE, OutputResourceKind::METADATA,
                          OutputResourceKind::GUI_COMPOSITE})
  {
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
      case OutputResourceKind::GUI_COMPOSITE:
        if (active->resources.gui.HasToken())
          activeToken = active->resources.gui.token->generation;
        break;
      case OutputResourceKind::RENDER_TARGET:
      case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
        break;
    }
    if (!activeToken)
      continue;
    size_t matching = 0;
    for (size_t i = 0; i < m_ownerBindings.size(); ++i)
    {
      const auto& binding = m_ownerBindings[i];
      if (binding.currentOwner == active->ownerIdentity || binding.kind != kind ||
          binding.lifecycle != OutputOwnerBindingLifecycle::ACTIVE ||
          !binding.requirement.HasToken() ||
          binding.requirement.token->generation != *activeToken)
        continue;
      transfer.push_back(i);
      ++matching;
    }
    if (matching > 1)
      return OutputOwnerBindingStatus::INVALID;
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
  {
    m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::ACTIVE;
    m_ownerBindings[index].currentOwner = active->ownerIdentity;
  }
  for (const size_t index : transfer)
  {
    auto& binding = m_ownerBindings[index];
    binding.currentOwner = active->ownerIdentity;
    if (binding.kind == OutputResourceKind::SURFACE)
    {
      const auto candidateOwner = std::find_if(
          m_ownerBindings.begin(), m_ownerBindings.end(), [&](const auto& candidate)
          {
            return candidate.correlation == correlation &&
                   candidate.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
                   candidate.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
          });
      if (candidateOwner != m_ownerBindings.end())
        binding.ownerInstanceIdentity = candidateOwner->ownerInstanceIdentity;
    }
  }
  if (!retire.empty() || !terminalize.empty() || !activate.empty() || !transfer.empty())
    BumpOwnerBindingRevision();
  return foundRequired ? OutputOwnerBindingStatus::BOUND : OutputOwnerBindingStatus::DUPLICATE;
}

OutputOwnerBindingStatus VideoOutputShadowObserver::PrepareOwnerBindingPromotion(
    OutputTransitionCorrelation correlation,
    OutputCoordinatorActivationTicket activation,
    OutputOwnerBindingPromotionTicket& ticket,
    OutputOwnerBindingPromotionDiagnostics* diagnostics,
    std::optional<uint64_t> successorSurfaceResourceGeneration) const noexcept
{
  ticket = {};
  if (diagnostics)
    *diagnostics = {};
  const auto invalid = [&](OutputOwnerBindingPromotionFailure failure,
                           std::optional<OutputResourceKind> kind = std::nullopt,
                           size_t matching = 0) {
    if (diagnostics)
    {
      diagnostics->failure = failure;
      diagnostics->resourceKind = kind;
      diagnostics->matchingBindings = matching;
    }
    return OutputOwnerBindingStatus::INVALID;
  };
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
    return invalid(OutputOwnerBindingPromotionFailure::ACTIVATION_SURFACE_TOKEN,
                   OutputResourceKind::SURFACE);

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
      case OutputResourceKind::RUNTIME_OUTPUT_TARGET: return nullptr;
      case OutputResourceKind::GUI_COMPOSITE: return &pending->preparedResources.gui;
      case OutputResourceKind::SURFACE: return nullptr;
    }
    return nullptr;
  };
  const auto actionFor = [&](OutputResourceKind kind) {
    switch (kind)
    {
      case OutputResourceKind::SURFACE: return changes.surface;
      case OutputResourceKind::METADATA:
        return RequiresMetadataOwnerReplacement(changes, *pending)
                   ? OutputContractAction::UPDATE_IMAGE_DESCRIPTION
                   : OutputContractAction::NONE;
      case OutputResourceKind::RENDER_TARGET: return changes.target;
      case OutputResourceKind::RUNTIME_OUTPUT_TARGET: return OutputContractAction::NONE;
      case OutputResourceKind::GUI_COMPOSITE:
        return RequiresGuiCompositeOwnerReplacement(changes, *pending)
                   ? OutputContractAction::UPDATE_GUI_COMPOSITE
                   : OutputContractAction::NONE;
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
        return invalid(OutputOwnerBindingPromotionFailure::READY_REQUIREMENT_WITHOUT_TOKEN, kind);
      if (expected->state == OutputResourceRequirementState::NOT_REQUIRED && expected->HasToken())
        return invalid(OutputOwnerBindingPromotionFailure::NOT_REQUIRED_REQUIREMENT_WITH_TOKEN,
                       kind);
      if (kind == OutputResourceKind::RENDER_TARGET &&
          expected->state == OutputResourceRequirementState::NOT_REQUIRED)
      {
        // T is semantic/frame qualification. It has no persistent native owner binding; the
        // runtime-local output graph has its own RUNTIME_OUTPUT_TARGET identity below.
        continue;
      }

      size_t matching = 0;
      for (size_t i = 0; i < m_ownerBindings.size(); ++i)
      {
        const auto& binding = m_ownerBindings[i];
        if (binding.correlation != correlation || binding.kind != kind)
          continue;
        if (!sameRequirement(binding.requirement, *expected) &&
            binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL)
          return invalid(OutputOwnerBindingPromotionFailure::CHANGED_BINDING_REQUIREMENT, kind);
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
        return invalid(OutputOwnerBindingPromotionFailure::CHANGED_BINDING_COUNT, kind, matching);
    }

    // A runtime candidate owns a new output graph/pool even when its semantic target contract
    // compares equal to the predecessor. Bind that physical owner independently of T changes.
    if (pending->preparedResources.runtimeOutputTarget)
    {
      const auto& expected = *pending->preparedResources.runtimeOutputTarget;
      if (!expected.IsWellFormed() ||
          expected.state == OutputResourceRequirementState::REQUIRED_NOT_READY)
        return OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET;
      size_t matching = 0;
      for (size_t i = 0; i < m_ownerBindings.size(); ++i)
      {
        const auto& binding = m_ownerBindings[i];
        if (binding.correlation != correlation ||
            binding.kind != OutputResourceKind::RUNTIME_OUTPUT_TARGET)
          continue;
        if (!sameRequirement(binding.requirement, expected))
        {
          if (binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL)
            return invalid(OutputOwnerBindingPromotionFailure::RUNTIME_BINDING_REQUIREMENT,
                           OutputResourceKind::RUNTIME_OUTPUT_TARGET);
          continue;
        }
        if (expected.state == OutputResourceRequirementState::READY &&
            binding.lifecycle == OutputOwnerBindingLifecycle::PREPARED)
        {
          prepared.activate.push_back(i);
          if (binding.ownerInstanceIdentity)
          {
            if (prepared.successorOwnerInstanceIdentity)
              return invalid(
                  OutputOwnerBindingPromotionFailure::MULTIPLE_SUCCESSOR_RUNTIME_OWNERS,
                  OutputResourceKind::RUNTIME_OUTPUT_TARGET);
            prepared.successorOwnerInstanceIdentity = binding.ownerInstanceIdentity;
          }
          ++matching;
        }
        else if (expected.state == OutputResourceRequirementState::NOT_REQUIRED &&
                 binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL)
          ++matching;
      }
      if (matching != 1)
        return invalid(OutputOwnerBindingPromotionFailure::RUNTIME_BINDING_COUNT,
                       OutputResourceKind::RUNTIME_OUTPUT_TARGET, matching);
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
        return invalid(OutputOwnerBindingPromotionFailure::CANDIDATE_SURFACE_BINDING_COUNT,
                       OutputResourceKind::SURFACE, matching);
    }

    // Build the complete transfer/retirement plan before changing any lifecycle. Semantic
    // equality transfers the existing physical owner to the successor correlation. Runtime
    // output targets are the exception: a candidate runtime owns a fresh output graph/pool even
    // when semantic T compares equal, so its predecessor token retires independently.
    if (active)
    {
      if (!active->ownerIdentity.IsValid())
        return invalid(OutputOwnerBindingPromotionFailure::ACTIVE_OWNER_IDENTITY);
      for (const auto kind : {OutputResourceKind::SURFACE, OutputResourceKind::METADATA,
                              OutputResourceKind::RENDER_TARGET,
                              OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                              OutputResourceKind::GUI_COMPOSITE})
      {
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
          case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
            if (active->resources.runtimeOutputTarget &&
                active->resources.runtimeOutputTarget->HasToken())
              activeToken = active->resources.runtimeOutputTarget->token->generation;
            break;
          case OutputResourceKind::GUI_COMPOSITE:
            if (active->resources.gui.HasToken())
              activeToken = active->resources.gui.token->generation;
            break;
        }
        const bool hasSuccessorRuntimeOwner =
            pending->preparedResources.runtimeOutputTarget.has_value();
        const bool replaced =
            kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET
                ? hasSuccessorRuntimeOwner
                : actionFor(kind) != OutputContractAction::NONE;
        if (kind == OutputResourceKind::SURFACE && replaced &&
            active->physicalAvailability ==
                ActiveOutputRecord::PhysicalAvailability::PREVIOUS_SURFACE_DESTROYED)
        {
          size_t matching = 0;
          for (size_t i = 0; i < m_ownerBindings.size(); ++i)
          {
            const auto& binding = m_ownerBindings[i];
            if (binding.currentOwner == active->ownerIdentity &&
                binding.kind == kind && binding.lifecycle == OutputOwnerBindingLifecycle::TERMINAL &&
                binding.requirement.HasToken())
            {
              ++matching;
            }
          }
          if (matching != 1)
            return invalid(
                OutputOwnerBindingPromotionFailure::TERMINAL_PREDECESSOR_SURFACE_BINDING_COUNT,
                OutputResourceKind::SURFACE, matching);
          continue;
        }
        if (!activeToken)
          continue;
        size_t matching = 0;
        for (size_t i = 0; i < m_ownerBindings.size(); ++i)
        {
          const auto& binding = m_ownerBindings[i];
          if (binding.currentOwner != active->ownerIdentity ||
              binding.kind != kind || binding.lifecycle != OutputOwnerBindingLifecycle::ACTIVE ||
              !binding.requirement.HasToken() ||
              binding.requirement.token->generation != *activeToken)
            continue;
          // Transfer requires an exact external physical preparation owner. A metadata binding
          // scoped to a runtime candidate is valid when this transition replaces it: the exact
          // resource generation is retired with the predecessor. It must never be transferred
          // across runtime owners merely because semantic metadata compares equal.
          if (kind == OutputResourceKind::METADATA &&
              (!binding.ownerResourceGeneration ||
               (!replaced && binding.ownerInstanceIdentity)))
            return invalid(OutputOwnerBindingPromotionFailure::ACTIVE_METADATA_PROVENANCE, kind);
          if (!replaced)
            prepared.transfer.push_back(i);
          else if (kind == OutputResourceKind::SURFACE)
            prepared.terminalize.push_back(i);
          else
            prepared.retire.push_back(i);
          ++matching;
        }
        if (matching != 1)
          return invalid(OutputOwnerBindingPromotionFailure::ACTIVE_BINDING_COUNT, kind, matching);
      }
    }
  }
  catch (...)
  {
    return invalid(OutputOwnerBindingPromotionFailure::EXCEPTION);
  }

  // Seal only the registry entries this transaction will mutate. The append-only registry's
  // unrelated retirement completions may advance its global revision while exact Wayland
  // presentation feedback is outstanding; that must not revoke this plan. Any change to a
  // referenced physical binding remains a hard stale result.
  const auto seal = [&](size_t index)
  {
    if (std::none_of(prepared.sealedBindings.begin(), prepared.sealedBindings.end(),
                     [index](const auto& entry) { return entry.index == index; }))
      prepared.sealedBindings.push_back({index, m_ownerBindings[index]});
  };
  for (const size_t index : prepared.activate)
    seal(index);
  for (const size_t index : prepared.transfer)
    seal(index);
  for (const size_t index : prepared.retire)
    seal(index);
  for (const size_t index : prepared.terminalize)
    seal(index);

  const bool transfersSurface = std::any_of(
      prepared.transfer.begin(), prepared.transfer.end(), [&](size_t index)
      {
        return index < m_ownerBindings.size() &&
               m_ownerBindings[index].kind == OutputResourceKind::SURFACE;
      });
  if (successorSurfaceResourceGeneration)
  {
    if (*successorSurfaceResourceGeneration == 0 || !transfersSurface ||
        !prepared.successorOwnerInstanceIdentity)
      return invalid(OutputOwnerBindingPromotionFailure::SUCCESSOR_SURFACE_GENERATION,
                     OutputResourceKind::SURFACE);
    prepared.successorSurfaceResourceGeneration = successorSurfaceResourceGeneration;
    prepared.sealedSuccessorSurfaceResourceGeneration = successorSurfaceResourceGeneration;
  }

  ticket = std::move(prepared);
  return OutputOwnerBindingStatus::BOUND;
}

bool VideoOutputShadowObserver::IsOwnerBindingPromotionCurrent(
    const OutputOwnerBindingPromotionTicket& ticket) const noexcept
{
  if (!ticket.IsValid() || ticket.bindingRevision > m_ownerBindingRevision ||
      !m_coordinator.IsActivationTicketCurrent(ticket.activation))
    return false;
  const auto mutationIndicesAreSealed = [&](const std::vector<size_t>& indices)
  {
    return std::all_of(indices.begin(), indices.end(), [&](size_t index)
    {
      return index < m_ownerBindings.size() &&
             std::any_of(ticket.sealedBindings.begin(), ticket.sealedBindings.end(),
                         [index](const auto& sealed) { return sealed.index == index; });
    });
  };
  if (!mutationIndicesAreSealed(ticket.activate) ||
      !mutationIndicesAreSealed(ticket.transfer) ||
      !mutationIndicesAreSealed(ticket.retire) ||
      !mutationIndicesAreSealed(ticket.terminalize))
    return false;
  for (const auto& sealed : ticket.sealedBindings)
  {
    if (sealed.index >= m_ownerBindings.size() ||
        !SameSealedOwnerBinding(m_ownerBindings[sealed.index], sealed.binding))
      return false;
  }
  const auto& pending = m_coordinator.GetPending();
  return pending && m_coordinator.Correlate(pending->transitionGeneration) == ticket.correlation;
}

void VideoOutputShadowObserver::CommitOwnerBindingPromotion(
    const OutputOwnerBindingPromotionTicket& ticket) noexcept
{
  const bool sealedBindingsCurrent = ticket.IsValid() &&
      std::all_of(ticket.sealedBindings.begin(), ticket.sealedBindings.end(), [&](const auto& sealed)
      {
        return sealed.index < m_ownerBindings.size() &&
               SameSealedOwnerBinding(m_ownerBindings[sealed.index], sealed.binding);
      });
  assert(sealedBindingsCurrent);
  assert(m_coordinator.GetActive() &&
         m_coordinator.GetActive()->transitionGeneration == ticket.correlation.transitionGeneration &&
         m_coordinator.GetActive()->outputGeneration == ticket.activation.outputGeneration);
  if (!sealedBindingsCurrent ||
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
    {
      m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::ACTIVE;
      m_ownerBindings[index].currentOwner = ticket.activation.successorOwnerIdentity;
    }
  }
  for (const size_t index : ticket.transfer)
  {
    assert(index < m_ownerBindings.size());
    if (index < m_ownerBindings.size())
    {
      auto& binding = m_ownerBindings[index];
      binding.currentOwner = ticket.activation.successorOwnerIdentity;
      if (binding.kind == OutputResourceKind::SURFACE &&
          ticket.successorOwnerInstanceIdentity)
      {
        binding.ownerInstanceIdentity = ticket.successorOwnerInstanceIdentity;
        if (ticket.successorSurfaceResourceGeneration)
          binding.ownerResourceGeneration = ticket.successorSurfaceResourceGeneration;
      }
    }
  }
  BumpOwnerBindingRevision();
}

void VideoOutputShadowObserver::CommitOwnerBindingPromotionAfterValidation(
    const OutputOwnerBindingPromotionTicket& ticket) noexcept
{
  // The transition-service gate validated the complete sealed ticket before PTA mutation and
  // holds the service mutex throughout this commit sequence. There are no state-dependent
  // rejection branches after the physical authority changes.
  for (const size_t index : ticket.retire)
  {
    m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::RETIRING;
  }
  for (const size_t index : ticket.terminalize)
  {
    m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::TERMINAL;
  }
  for (const size_t index : ticket.activate)
  {
    m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::ACTIVE;
    m_ownerBindings[index].currentOwner = ticket.activation.successorOwnerIdentity;
  }
  for (const size_t index : ticket.transfer)
  {
    auto& binding = m_ownerBindings[index];
    binding.currentOwner = ticket.activation.successorOwnerIdentity;
    if (binding.kind == OutputResourceKind::SURFACE && ticket.successorOwnerInstanceIdentity)
    {
      binding.ownerInstanceIdentity = ticket.successorOwnerInstanceIdentity;
      if (ticket.successorSurfaceResourceGeneration)
        binding.ownerResourceGeneration = ticket.successorSurfaceResourceGeneration;
    }
  }
  BumpOwnerBindingRevision();
}

void VideoOutputShadowObserver::CommitOwnerBindingAbandonmentAfterValidation(
    const OutputActivationAbandonmentTicket& ticket) noexcept
{
  for (const size_t index : ticket.terminalizeCandidateBindings)
  {
    m_ownerBindings[index].lifecycle = OutputOwnerBindingLifecycle::TERMINAL;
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
                                      return candidate.correlation &&
                                             candidate.correlation->transitionGeneration ==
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
    case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
      resource = &record->runtimeOutputTarget;
      break;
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
                                      return candidate.correlation &&
                                             candidate.correlation->transitionGeneration ==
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
  const auto* coordinatedResource =
      record == m_coordinator.GetRetiring().end() ? nullptr : RetiringResource(*record, kind);
  if (record == m_coordinator.GetRetiring().end() || !coordinatedResource ||
      coordinatedResource->token != token)
  {
    // Candidate registration may qualify a runtime-owned surface without binding that surface
    // into the coordinator's prepared retirement set (for example, an unpresented successor
    // whose physical backing remains owned by the ACTIVE predecessor). The exact correlated
    // binding is still RETIRING, and the host calls this only after proving that resource's own
    // terminal condition. Do not submit its token to an unrelated resource slot in the same
    // coordinator retirement record.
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

OutputOwnerBindingStatus VideoOutputShadowObserver::MarkOwnerBindingRetiring(
    OutputActiveOwnerIdentity ownerIdentity,
    OutputResourceKind kind,
    OutputResourceToken token)
{
  if (!ownerIdentity.IsValid() || !token.IsValid())
    return OutputOwnerBindingStatus::INVALID;
  const auto binding = std::find_if(m_ownerBindings.begin(), m_ownerBindings.end(),
                                    [ownerIdentity, kind, token](const auto& candidate)
                                    {
                                      return candidate.currentOwner == ownerIdentity &&
                                             candidate.kind == kind &&
                                             candidate.requirement.HasToken() &&
                                             candidate.requirement.token == token;
                                    });
  if (binding == m_ownerBindings.end())
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  if (binding->lifecycle == OutputOwnerBindingLifecycle::RETIRING)
    return OutputOwnerBindingStatus::DUPLICATE;
  const auto record = std::find_if(m_coordinator.GetRetiring().begin(),
                                   m_coordinator.GetRetiring().end(),
                                   [ownerIdentity](const auto& candidate)
                                   { return candidate.ownerIdentity == ownerIdentity; });
  if (record == m_coordinator.GetRetiring().end())
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  const auto* resource = RetiringResource(*record, kind);
  if (!resource || resource->token != token ||
      resource->state != OutputResourceRetirementState::PENDING)
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  if (binding->lifecycle != OutputOwnerBindingLifecycle::ACTIVE &&
      binding->lifecycle != OutputOwnerBindingLifecycle::RETIRING)
    return OutputOwnerBindingStatus::INVALID;
  binding->lifecycle = OutputOwnerBindingLifecycle::RETIRING;
  BumpOwnerBindingRevision();
  return OutputOwnerBindingStatus::BOUND;
}

OutputOwnerRetirementResult VideoOutputShadowObserver::CompleteOwnerResourceRetirement(
    OutputActiveOwnerIdentity ownerIdentity,
    OutputResourceKind kind,
    OutputResourceToken token,
    OutputResourceCompletion completion)
{
  if (!ownerIdentity.IsValid() || !token.IsValid())
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  const auto binding = std::find_if(m_ownerBindings.begin(), m_ownerBindings.end(),
                                    [ownerIdentity, kind, token](const auto& candidate)
                                    {
                                      return candidate.currentOwner == ownerIdentity &&
                                             candidate.kind == kind &&
                                             candidate.requirement.HasToken() &&
                                             candidate.requirement.token == token &&
                                             candidate.lifecycle ==
                                                 OutputOwnerBindingLifecycle::RETIRING;
                                    });
  if (binding == m_ownerBindings.end())
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  const auto retiring = std::find_if(
      m_coordinator.GetRetiring().begin(), m_coordinator.GetRetiring().end(),
      [ownerIdentity](const auto& candidate) { return candidate.ownerIdentity == ownerIdentity; });
  if (retiring == m_coordinator.GetRetiring().end())
  {
    // Generic shadow invalidation can discard the coordinator record while preserving exact
    // RETIRING owner bindings for native owners to finish. The host reaches this path only after
    // proving this resource's own terminal condition; consume that exact owner/token once instead
    // of submitting it to a coordinator record that no longer exists.
    binding->lifecycle = completion == OutputResourceCompletion::TERMINAL_SUCCESS
                             ? OutputOwnerBindingLifecycle::TERMINAL
                             : OutputOwnerBindingLifecycle::FAILED;
    BumpOwnerBindingRevision();
    return {completion == OutputResourceCompletion::TERMINAL_SUCCESS
                ? OutputOwnerRetirementStatus::TERMINAL_AFTER_COORDINATOR_INVALIDATION
                : OutputOwnerRetirementStatus::FAILED,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  }
  const auto result = m_coordinator.CompleteRetiringResource(
      ownerIdentity, kind, token.generation, completion);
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

OutputCoordinatorResult VideoOutputShadowObserver::PreparePhysicalActivationPlan(
    OutputTransitionCorrelation correlation,
    PhysicalActivationPlan& plan,
    PhysicalActivationPlanContext context)
{
  const auto& pending = m_coordinator.GetPending();
  if (!correlation.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != correlation)
    return {OutputCoordinatorResultCode::STALE_TRANSITION, correlation.transitionGeneration};
  return m_coordinator.PreparePhysicalActivationPlan(correlation, plan, std::move(context));
}

OutputCoordinatorResult VideoOutputShadowObserver::PrepareCoordinatorActivation(
    const PhysicalActivationPlan& plan,
    std::optional<OutputResourceToken> surfaceToken,
    std::optional<uint64_t> activationAttemptGeneration,
    OutputCoordinatorActivationTicket& ticket)
{
  return m_coordinator.PrepareActivation(plan, surfaceToken, activationAttemptGeneration, ticket);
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

OutputCoordinatorResult VideoOutputShadowObserver::BeginCoordinatorDestructiveActivation(
    const PhysicalActivationPlan& plan)
{
  return m_coordinator.BeginDestructiveActivation(plan);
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
    if (!active.ownerIdentity.IsValid())
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
              correlation.transitionGeneration};
    size_t matches{};
    for (size_t i = 0; i < m_ownerBindings.size(); ++i)
    {
      const auto& binding = m_ownerBindings[i];
      if (binding.currentOwner == active.ownerIdentity &&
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

OutputCoordinatorResult VideoOutputShadowObserver::RecordCoordinatorSurfaceDisposition(
    const PhysicalActivationPlan& plan,
    uint64_t activationAttemptGeneration,
    PreviousSurfaceDisposition disposition)
{
  const auto& pending = m_coordinator.GetPending();
  if (!plan.IsValid() || !pending ||
      m_coordinator.Correlate(pending->transitionGeneration) != plan.correlation ||
      (disposition != plan.expectedDisposition &&
       disposition != PreviousSurfaceDisposition::PRESERVED) ||
      !m_coordinator.IsPhysicalActivationPlanCurrent(plan))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            plan.correlation.transitionGeneration};

  std::optional<size_t> terminalSurfaceBinding;
  if (disposition != PreviousSurfaceDisposition::PRESERVED && m_coordinator.GetActive())
  {
    const auto& active = *m_coordinator.GetActive();
    if (!active.resources.surface || !active.resources.surface->IsValid() ||
        !active.ownerIdentity.IsValid())
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
              plan.correlation.transitionGeneration};
    size_t matches{};
    for (size_t i = 0; i < m_ownerBindings.size(); ++i)
    {
      const auto& binding = m_ownerBindings[i];
      if (binding.currentOwner == active.ownerIdentity &&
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
              plan.correlation.transitionGeneration};
  }

  const auto result = m_coordinator.RecordPreviousSurfaceDisposition(
      plan, activationAttemptGeneration, disposition);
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

void VideoOutputShadowObserver::CommitCoordinatorActivationAfterValidation() noexcept
{
  m_coordinator.CommitActivationAfterValidation();
}

void VideoOutputShadowObserver::CancelCoordinatorActivation(
    OutputCoordinatorActivationTicket ticket) noexcept
{
  m_coordinator.CancelActivation(ticket);
}

VideoOutputShadowObservation VideoOutputShadowObserver::Observe(
    const CurrentOutputMailboxEvent& event, uint64_t currentQualificationGeneration,
    std::optional<PresentationTargetUseCorrelation> exactActiveTarget)
{
  return CommitPrepared(PrepareVideoOutputShadowEvent(event), currentQualificationGeneration,
                        std::move(exactActiveTarget));
}

PreparedVideoOutputShadowEvent PrepareVideoOutputShadowEvent(const CurrentOutputMailboxEvent& event)
{
  PreparedVideoOutputShadowEvent prepared{event, std::nullopt};
  if (event.type == CurrentOutputMailboxEventType::COMMAND && event.command &&
      event.command->preparation)
  {
    prepared.build = BuildVideoOutputContracts(event.command->policy, *event.command->preparation);
  }
  else if (event.type == CurrentOutputMailboxEventType::COMMAND && event.command &&
           event.command->authorization.owner ==
               OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST &&
           event.command->runtimeOutputContracts)
  {
    VideoOutputContractBuildResult build;
    build.status = VideoOutputContractBuildStatus::VALID;
    build.contracts = *event.command->runtimeOutputContracts;
    prepared.build = std::move(build);
  }
  return prepared;
}

bool VideoOutputShadowObserver::StageExistingPhysicalBaseline(
    OutputExistingPhysicalBaselineFacts facts) noexcept
{
  if (!facts.IsValid() || m_coordinator.GetActive())
    return false;
  if (m_existingPhysicalBaseline)
  {
    const auto& current = *m_existingPhysicalBaseline;
    return current.targetUse == facts.targetUse && current.runtimeOwner == facts.runtimeOwner &&
           current.runtimeGeneration == facts.runtimeGeneration &&
           current.swapchainGeneration == facts.swapchainGeneration &&
           current.executionContextGeneration == facts.executionContextGeneration &&
           current.surface == facts.surface;
  }
  m_existingPhysicalBaseline = std::move(facts);
  m_baselineAdoptionDecisionLogged = false;
  return true;
}

OutputCoordinatorResult VideoOutputShadowObserver::AdoptExistingPhysicalBaseline(
    const OutputExistingPhysicalBaselineFacts& facts,
    const VideoOutputContracts& contracts) noexcept
{
  const bool guiOnlyBaseline =
      contracts.participants == OutputParticipantComposition::GUI_ONLY &&
      !contracts.videoRenderTargetRequired;
  if (!facts.IsValid() || contracts.surface.encoding != facts.surface.encoding ||
      contracts.surface.channelDepth != facts.surface.channelDepth ||
      contracts.surface.range != facts.surface.range)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};

  if (const auto& active = m_coordinator.GetActive())
  {
    // Re-validating the already adopted physical baseline is not a new coordinator
    // mutation. A separately pending successor may coexist with that still-drawable
    // ACTIVE baseline, so it must not make exact baseline lookup fail closed.
    const bool activeDrawable = active->IsDrawable();
    const bool activeTargetMatches = active->targetUse == facts.targetUse;
    const bool activeContractsMatch = HasSameVideoOutputContracts(active->contracts, contracts);
    const auto& activeContracts = active->contracts;
    const bool surfaceContractMatches =
        HasSamePhysicalOutputSurfaceContract(activeContracts.surface, contracts.surface);
    const bool metadataContractMatches =
        HasSameOutputImageDescriptionContract(activeContracts.metadata, contracts.metadata);
    const bool participantContractMatches = activeContracts.participants == contracts.participants;
    const bool renderTargetRequirementMatches =
        activeContracts.videoRenderTargetRequired == contracts.videoRenderTargetRequired;
    const bool targetContractMatches =
        !activeContracts.videoRenderTargetRequired ||
        HasSameVideoRenderTargetContract(activeContracts.target, contracts.target);
    const bool geometryMatches = activeContracts.outputWidth == contracts.outputWidth &&
                                 activeContracts.outputHeight == contracts.outputHeight &&
                                 activeContracts.executionContextGeneration ==
                                     contracts.executionContextGeneration;
    const bool guiContractMatches = HasSameGuiCompositeContract(activeContracts.gui, contracts.gui);
    const auto bindings = OwnerBindingsFor(active->ownerIdentity);
    const auto exactActiveBinding = [&](OutputResourceKind kind,
                                        const std::optional<OutputResourceToken>& token,
                                        uint64_t ownerResourceGeneration)
    {
      return token && std::count_if(bindings.begin(), bindings.end(), [&](const auto& binding)
      {
        // Candidate registration intentionally leaves ownerResourceGeneration absent for both
        // physical bindings. When a producer supplies it, it must match; otherwise the exact
        // coordinator token, active owner, and the already-resolved PTA/runtime tuple provide the
        // generation qualification. A SURFACE may additionally retain an earlier creation owner
        // after the activation transaction transferred its current ownership.
        const bool resourceGenerationMatches =
            !binding.ownerResourceGeneration ||
            binding.ownerResourceGeneration == ownerResourceGeneration;
        const bool creationLineageMatches =
            kind == OutputResourceKind::SURFACE
                ? binding.creationOwnerInstanceIdentity &&
                      binding.creationOwnerInstanceIdentity->IsValid()
                : binding.creationOwnerInstanceIdentity == facts.runtimeOwner;
        return binding.kind == kind && binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE &&
               binding.requirement.HasToken() && binding.requirement.token == token &&
               resourceGenerationMatches && binding.currentOwner == active->ownerIdentity &&
               binding.ownerInstanceIdentity == facts.runtimeOwner &&
               creationLineageMatches;
      }) == 1;
    };
    const bool surfaceBindingMatches =
        active->resources.surface &&
        exactActiveBinding(OutputResourceKind::SURFACE, active->resources.surface,
                           facts.swapchainGeneration);
    const bool runtimeTargetBindingMatches =
        active->resources.runtimeOutputTarget &&
        active->resources.runtimeOutputTarget->state == OutputResourceRequirementState::READY &&
        exactActiveBinding(OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                           active->resources.runtimeOutputTarget->token,
                           facts.runtimeGeneration);
    if (!activeDrawable || !activeTargetMatches || !activeContractsMatch ||
        !surfaceBindingMatches || !runtimeTargetBindingMatches)
    {
      CLog::Log(LOGWARNING,
                "BASELINE-ADOPT stage=ACTIVE_REVALIDATION result=REJECTED "
                "activeOwner={} activeTargetGeneration={} factsTargetGeneration={} "
                "activeDrawable={} targetMatches={} contractsMatch={} surfaceBindingMatches={} "
                "runtimeTargetBindingMatches={} bindingCount={} runtimeOwner={} "
                "contractSurface={} contractMetadata={} contractParticipants={} "
                "contractRenderTargetRequired={} contractTarget={} contractGeometry={} "
                "contractGui={} "
                "runtimeGeneration={} swapchainGeneration={}",
                active->ownerIdentity.value,
                active->targetUse ? active->targetUse->targetGeneration.value : 0,
                facts.targetUse.targetGeneration.value, activeDrawable, activeTargetMatches,
                activeContractsMatch, surfaceBindingMatches, runtimeTargetBindingMatches,
                bindings.size(), facts.runtimeOwner.value, surfaceContractMatches,
                metadataContractMatches, participantContractMatches,
                renderTargetRequirementMatches, targetContractMatches, geometryMatches,
                guiContractMatches, facts.runtimeGeneration,
                facts.swapchainGeneration);
      return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};
    }

    return {OutputCoordinatorResultCode::ADOPTED_BASELINE, 0, active->outputGeneration};
  }

  // A first physical baseline is GUI_ONLY. A VIDEO_GUI contract is admissible here only as an
  // exact revalidation of an already-active coordinator record; it must never seed a new baseline.
  if (!guiOnlyBaseline)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};

  if (!m_coordinator.GetRetiring().empty())
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};

  const auto surfaceToken = m_coordinator.AllocateResourceToken();
  const auto runtimeTargetToken = m_coordinator.AllocateResourceToken();
  if (!surfaceToken || !runtimeTargetToken)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED};
  try
  {
    m_ownerBindings.reserve(m_ownerBindings.size() + 5);
  }
  catch (...)
  {
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  }

  OutputResourceTokens resources;
  resources.surface = *surfaceToken;
  resources.metadata = OutputResourceRequirement::NotRequired();
  resources.target = OutputResourceRequirement::NotRequired();
  resources.runtimeOutputTarget = OutputResourceRequirement::Ready(*runtimeTargetToken);
  resources.gui = OutputResourceRequirement::NotRequired();
  const auto adopted = m_coordinator.AdoptExistingOutputBaseline(facts.targetUse, contracts,
                                                                  resources);
  if (adopted.code != OutputCoordinatorResultCode::ADOPTED_BASELINE)
    return adopted;

  const auto owner = m_coordinator.GetActive()->ownerIdentity;
  m_ownerBindings.push_back({std::nullopt, owner, OutputResourceKind::SURFACE,
                             OutputResourceRequirement::Ready(*surfaceToken),
                             facts.swapchainGeneration, facts.runtimeOwner, facts.runtimeOwner,
                             OutputOwnerBindingLifecycle::ACTIVE});
  m_ownerBindings.push_back({std::nullopt, owner, OutputResourceKind::METADATA,
                             OutputResourceRequirement::NotRequired(), std::nullopt, std::nullopt,
                             std::nullopt, OutputOwnerBindingLifecycle::TERMINAL});
  m_ownerBindings.push_back({std::nullopt, owner, OutputResourceKind::RENDER_TARGET,
                             OutputResourceRequirement::NotRequired(), std::nullopt, std::nullopt,
                             std::nullopt, OutputOwnerBindingLifecycle::TERMINAL});
  m_ownerBindings.push_back({std::nullopt, owner, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                             OutputResourceRequirement::Ready(*runtimeTargetToken),
                             facts.runtimeGeneration, facts.runtimeOwner, facts.runtimeOwner,
                             OutputOwnerBindingLifecycle::ACTIVE});
  m_ownerBindings.push_back({std::nullopt, owner, OutputResourceKind::GUI_COMPOSITE,
                             OutputResourceRequirement::NotRequired(), std::nullopt, std::nullopt,
                             std::nullopt, OutputOwnerBindingLifecycle::TERMINAL});
  BumpOwnerBindingRevision();
  return adopted;
}

void VideoOutputShadowObserver::TryCompletePresentedGuiSdrPending() noexcept
{
  const auto& pending = m_coordinator.GetPending();
  const auto& active = m_coordinator.GetActive();
  const auto correlation = pending ? m_coordinator.Correlate(pending->transitionGeneration)
                                   : std::nullopt;
  if (!m_presentedGuiSdrCompletion || !m_cancelledRuntimeCandidate || !pending ||
      !active || !correlation ||
      active->ownerIdentity != m_presentedGuiSdrCompletion->activeOwner ||
      active->targetUse != m_presentedGuiSdrCompletion->target ||
      m_cancelledRuntimeCandidate->correlation != *correlation ||
      !m_currentCommand || !m_currentCommand->runtimeOutputCandidateScope ||
      m_currentCommand->authorization.owner != OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST ||
      m_currentCommand->authorization.targetUse != pending->authorization.targetUse ||
      m_currentCommand->authorization.runtimeOutputRequest !=
          pending->authorization.runtimeOutputRequest ||
      m_currentCommand->runtimeOutputCandidateScope->runtimeCandidateOwner !=
          m_cancelledRuntimeCandidate->owner)
    return;

  // All owner obligations under the cancelled correlation must be terminal.
  // A later runtime candidate (or a GUI binding still waiting on retirement)
  // keeps the request live; no broad reset or forced retirement is permitted.
  if (std::any_of(m_ownerBindings.begin(), m_ownerBindings.end(), [&](const auto& binding)
      {
        return binding.correlation == *correlation &&
               binding.lifecycle != OutputOwnerBindingLifecycle::TERMINAL;
      }) ||
      !m_coordinator.CompleteSupersededGuiSdrPending(
          *correlation, m_presentedGuiSdrCompletion->target))
    return;

  CLog::Log(LOGDEBUG,
            "OUTPUT-COORDINATOR-MUTATION operation=completed-gui-sdr-request "
            "result=FULFILLED_BY_PRESENTED_BASELINE correlation={}:{} cancelledOwner={} "
            "presentedTarget={}",
            correlation->coordinatorLifetimeIdentity.value, correlation->transitionGeneration,
            m_cancelledRuntimeCandidate->owner.value,
            m_presentedGuiSdrCompletion->target.targetGeneration.value);
  m_currentCommand.reset();
  m_authorization.reset();
  m_cancelledRuntimeCandidate.reset();
  m_presentedGuiSdrCompletion.reset();
}

OutputCoordinatorResult VideoOutputShadowObserver::AdoptPresentedGuiSdrReplacement(
    const OutputPresentedGuiSdrPredecessor& predecessor,
    const OutputExistingPhysicalBaselineFacts& successor,
    const VideoOutputContracts& contracts) noexcept
{
  return AdoptPresentedGuiReplacement(
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration, successor, contracts, false);
}

OutputCoordinatorResult VideoOutputShadowObserver::AdoptPresentedGuiGeometryReplacement(
    const OutputPresentedGuiGeometryPredecessor& predecessor,
    const OutputExistingPhysicalBaselineFacts& successor,
    const VideoOutputContracts& contracts) noexcept
{
  return AdoptPresentedGuiReplacement(
      predecessor.targetUse, predecessor.runtimeOwner, predecessor.runtimeGeneration,
      predecessor.swapchainGeneration, successor, contracts, true);
}

OutputCoordinatorResult VideoOutputShadowObserver::AdoptPresentedGuiReplacement(
    const PresentationTargetUseCorrelation& predecessorTargetUse,
    OutputOwnerInstanceIdentity predecessorRuntimeOwner,
    uint64_t predecessorRuntimeGeneration,
    uint64_t predecessorSwapchainGeneration,
    const OutputExistingPhysicalBaselineFacts& successor,
    const VideoOutputContracts& contracts,
    bool geometryOnly) noexcept
{
  const auto& predecessorOutput = predecessorTargetUse.targetIdentity.output;
  const auto& successorOutput = successor.targetUse.targetIdentity.output;
  auto expectedSuccessorIdentity = predecessorTargetUse.targetIdentity;
  if (geometryOnly)
    expectedSuccessorIdentity.drawable = successor.targetUse.targetIdentity.drawable;
  const bool exactGeometryRelation =
      geometryOnly && predecessorTargetUse.targetIdentity.drawable !=
                           successor.targetUse.targetIdentity.drawable &&
      expectedSuccessorIdentity == successor.targetUse.targetIdentity;
  const bool exactSdrRelation =
      !geometryOnly && predecessorTargetUse.targetIdentity == successor.targetUse.targetIdentity &&
      predecessorOutput.surfaceEncoding == OutputSurfaceEncoding::SDR &&
      predecessorOutput.targetEncoding == OutputEncoding::SDR_BT709;
  const bool crossDomainVideo =
      !geometryOnly &&
      predecessorTargetUse.targetIdentity.surface == successor.targetUse.targetIdentity.surface &&
      predecessorTargetUse.targetIdentity.drawable == successor.targetUse.targetIdentity.drawable &&
      predecessorOutput.surfaceEncoding == OutputSurfaceEncoding::PQ &&
      predecessorOutput.primaries == OutputColorPrimaries::BT2020 &&
      predecessorOutput.transfer == OutputColorTransfer::PQ &&
      predecessorOutput.targetEncoding == OutputEncoding::PQ_BT2020 &&
      successorOutput.surfaceEncoding == OutputSurfaceEncoding::SDR &&
      successorOutput.primaries == OutputColorPrimaries::BT709 &&
      successorOutput.transfer == OutputColorTransfer::SDR &&
      successorOutput.targetEncoding == OutputEncoding::SDR_BT709;
  const bool successorContractValid =
      contracts.surface.encoding == OutputSurfaceEncoding::SDR &&
      contracts.surface.encoding == successor.surface.encoding &&
      contracts.surface.channelDepth == successor.surface.channelDepth &&
      contracts.surface.range == successor.surface.range &&
      contracts.participants == OutputParticipantComposition::GUI_ONLY &&
      !contracts.videoRenderTargetRequired &&
      contracts.executionContextGeneration == successor.executionContextGeneration &&
      successorOutput.surfaceEncoding == contracts.surface.encoding &&
      successorOutput.primaries == contracts.metadata.primaries &&
      successorOutput.transfer == contracts.metadata.transfer &&
      successorOutput.range == contracts.surface.range &&
      successorOutput.targetEncoding == OutputEncoding::SDR_BT709;
  if (!predecessorTargetUse.IsValid() || !predecessorRuntimeOwner.IsValid() ||
      predecessorRuntimeGeneration == 0 || predecessorSwapchainGeneration == 0 ||
      !successor.IsValid() || predecessorRuntimeOwner == successor.runtimeOwner ||
      predecessorSwapchainGeneration == successor.swapchainGeneration ||
      predecessorTargetUse.targetGeneration == successor.targetUse.targetGeneration ||
      !(exactGeometryRelation || exactSdrRelation || crossDomainVideo) ||
      !successorContractValid ||
      (crossDomainVideo &&
       (successor.drawableWidth == 0 || successor.drawableHeight == 0 ||
        contracts.outputWidth != successor.drawableWidth ||
        contracts.outputHeight != successor.drawableHeight ||
        contracts.executionContextGeneration != successor.executionContextGeneration)) ||
      (geometryOnly &&
       (successor.drawableWidth == 0 || successor.drawableHeight == 0 ||
        contracts.outputWidth != successor.drawableWidth ||
        contracts.outputHeight != successor.drawableHeight ||
        contracts.executionContextGeneration != successor.executionContextGeneration)))
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};

  const auto& active = m_coordinator.GetActive();
  if (!active || !active->IsDrawable() || active->targetUse != predecessorTargetUse ||
      !active->resources.surface || !active->resources.runtimeOutputTarget ||
      !active->resources.runtimeOutputTarget->HasToken())
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};
  const auto oldOwner = active->ownerIdentity;
  const auto oldSurface = *active->resources.surface;
  const auto oldRuntimeTarget = *active->resources.runtimeOutputTarget->token;
  const auto bindings = OwnerBindingsFor(oldOwner);
  const auto matching = [&](OutputResourceKind kind, OutputResourceToken token,
                            uint64_t resourceGeneration)
  {
    return std::count_if(bindings.begin(), bindings.end(), [&](const auto& binding)
    {
      return binding.kind == kind && binding.currentOwner == oldOwner &&
             binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE &&
             binding.requirement.HasToken() && binding.requirement.token == token &&
             binding.ownerInstanceIdentity == predecessorRuntimeOwner &&
             (!binding.ownerResourceGeneration ||
              *binding.ownerResourceGeneration == resourceGeneration) &&
             binding.creationOwnerInstanceIdentity &&
             binding.creationOwnerInstanceIdentity->IsValid();
    }) == 1;
  };
  const auto matchingRuntimeOutputTarget = [&]
  {
    return std::count_if(bindings.begin(), bindings.end(), [&](const auto& binding)
    {
      return binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
             binding.currentOwner == oldOwner &&
             binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE &&
             binding.requirement.HasToken() && binding.requirement.token == oldRuntimeTarget &&
             binding.ownerInstanceIdentity == predecessorRuntimeOwner &&
             (!binding.ownerResourceGeneration ||
              *binding.ownerResourceGeneration == predecessorRuntimeGeneration) &&
             binding.creationOwnerInstanceIdentity == predecessorRuntimeOwner;
    }) == 1;
  };
  const auto matchingAdditional = [&](OutputResourceKind kind,
                                      const OutputResourceRequirement& requirement,
                                      std::optional<uint64_t> exactGeneration = std::nullopt)
  {
    const auto count = std::count_if(bindings.begin(), bindings.end(), [&](const auto& binding)
    {
      return binding.kind == kind && binding.currentOwner == oldOwner &&
             binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
    });
    if (requirement.state == OutputResourceRequirementState::NOT_REQUIRED)
      return count == 0;
    if (!requirement.HasToken())
      return false;
    return count == 1 &&
           std::count_if(bindings.begin(), bindings.end(), [&](const auto& binding)
           {
             return binding.kind == kind && binding.currentOwner == oldOwner &&
                    binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE &&
                    binding.requirement == requirement &&
                    binding.ownerInstanceIdentity == predecessorRuntimeOwner &&
                    binding.ownerResourceGeneration && *binding.ownerResourceGeneration != 0 &&
                    (!exactGeneration || binding.ownerResourceGeneration == exactGeneration) &&
                    binding.creationOwnerInstanceIdentity == predecessorRuntimeOwner;
           }) == 1;
  };
  const size_t expectedActiveBindings =
      2 + static_cast<size_t>(active->resources.metadata.HasToken()) +
      static_cast<size_t>(active->resources.target.HasToken()) +
      static_cast<size_t>(active->resources.gui.HasToken());
  const auto activeBindingCount =
      std::count_if(bindings.begin(), bindings.end(), [&](const auto& binding)
  {
    return binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
  });
  const bool exactCrossDomainPredecessorBindings =
      !crossDomainVideo ||
      (active->contracts.participants == OutputParticipantComposition::VIDEO_GUI &&
       active->contracts.videoRenderTargetRequired &&
       active->contracts.surface.encoding == OutputSurfaceEncoding::PQ &&
       active->contracts.metadata.encoding == OutputSurfaceEncoding::PQ &&
       active->contracts.metadata.primaries == OutputColorPrimaries::BT2020 &&
       active->contracts.metadata.transfer == OutputColorTransfer::PQ &&
       active->contracts.target.encoding == OutputEncoding::PQ_BT2020 &&
       active->contracts.gui.encoding == GuiCompositeEncoding::SDR_IN_PQ &&
       predecessorOutput.primaries == active->contracts.metadata.primaries &&
       predecessorOutput.transfer == active->contracts.metadata.transfer &&
       predecessorOutput.range == active->contracts.surface.range &&
       predecessorOutput.targetEncoding == active->contracts.target.encoding &&
       predecessorOutput.primaries == active->contracts.target.primaries &&
       predecessorOutput.transfer == active->contracts.target.transfer &&
       predecessorOutput.range == active->contracts.target.range &&
       active->contracts.metadata.range == predecessorOutput.range &&
       active->contracts.gui.range == predecessorOutput.range &&
       active->contracts.outputWidth == contracts.outputWidth &&
       active->contracts.outputHeight == contracts.outputHeight &&
       active->contracts.executionContextGeneration == contracts.executionContextGeneration &&
       matchingAdditional(OutputResourceKind::METADATA, active->resources.metadata) &&
       matchingAdditional(OutputResourceKind::RENDER_TARGET, active->resources.target) &&
       matchingAdditional(OutputResourceKind::GUI_COMPOSITE, active->resources.gui) &&
       static_cast<size_t>(activeBindingCount) == expectedActiveBindings);
  // A correlated SDR GUI activation owns a runtime-local GUI_COMPOSITE token as well
  // as its surface and runtime target. An uncorrelated baseline has no such token.
  // Both are valid predecessors, but every claimed resource must have exact ownership.
  const bool exactGuiOnlyPredecessorBindings =
      crossDomainVideo ||
      (active->resources.metadata.state == OutputResourceRequirementState::NOT_REQUIRED &&
       active->resources.target.state == OutputResourceRequirementState::NOT_REQUIRED &&
       matchingAdditional(OutputResourceKind::METADATA, active->resources.metadata) &&
       matchingAdditional(OutputResourceKind::RENDER_TARGET, active->resources.target) &&
       matchingAdditional(OutputResourceKind::GUI_COMPOSITE, active->resources.gui,
                          predecessorRuntimeGeneration) &&
       static_cast<size_t>(activeBindingCount) == expectedActiveBindings);
  if (!matching(OutputResourceKind::SURFACE, oldSurface, predecessorSwapchainGeneration) ||
      !matchingRuntimeOutputTarget() || !exactGuiOnlyPredecessorBindings ||
      !exactCrossDomainPredecessorBindings)
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};

  try
  {
    m_ownerBindings.reserve(m_ownerBindings.size() + 5);
  }
  catch (...)
  {
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  }
  const auto surfaceToken = m_coordinator.AllocateResourceToken();
  const auto runtimeToken = m_coordinator.AllocateResourceToken();
  if (!surfaceToken || !runtimeToken)
    return {OutputCoordinatorResultCode::GENERATION_EXHAUSTED};

  OutputResourceTokens resources;
  resources.surface = *surfaceToken;
  resources.metadata = OutputResourceRequirement::NotRequired();
  resources.target = OutputResourceRequirement::NotRequired();
  resources.runtimeOutputTarget = OutputResourceRequirement::Ready(*runtimeToken);
  resources.gui = OutputResourceRequirement::NotRequired();
  const auto adopted = geometryOnly
                           ? m_coordinator.ReplacePresentedGuiGeometryBaseline(
                                 predecessorTargetUse, successor.targetUse, contracts, resources)
                           : m_coordinator.ReplacePresentedGuiSdrBaseline(
                                 predecessorTargetUse, successor.targetUse, contracts, resources);
  if (adopted.code != OutputCoordinatorResultCode::ADOPTED_GUI_SDR_REPLACEMENT)
    return adopted;

  // The coordinator now owns the exact retiring predecessor. Its token completion
  // still requires the real native owner's terminal evidence.
  for (auto& binding : m_ownerBindings)
  {
    if (binding.currentOwner == oldOwner &&
        binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE)
      binding.lifecycle = OutputOwnerBindingLifecycle::RETIRING;
  }
  const auto newOwner = m_coordinator.GetActive()->ownerIdentity;
  m_ownerBindings.push_back({std::nullopt, newOwner, OutputResourceKind::SURFACE,
                             OutputResourceRequirement::Ready(*surfaceToken),
                             successor.swapchainGeneration, successor.runtimeOwner,
                             successor.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
  m_ownerBindings.push_back({std::nullopt, newOwner, OutputResourceKind::METADATA,
                             OutputResourceRequirement::NotRequired(), std::nullopt,
                             std::nullopt, std::nullopt, OutputOwnerBindingLifecycle::TERMINAL});
  m_ownerBindings.push_back({std::nullopt, newOwner, OutputResourceKind::RENDER_TARGET,
                             OutputResourceRequirement::NotRequired(), std::nullopt,
                             std::nullopt, std::nullopt, OutputOwnerBindingLifecycle::TERMINAL});
  m_ownerBindings.push_back({std::nullopt, newOwner, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                             OutputResourceRequirement::Ready(*runtimeToken),
                             successor.runtimeGeneration, successor.runtimeOwner,
                             successor.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
  m_ownerBindings.push_back({std::nullopt, newOwner, OutputResourceKind::GUI_COMPOSITE,
                             OutputResourceRequirement::NotRequired(), std::nullopt,
                             std::nullopt, std::nullopt, OutputOwnerBindingLifecycle::TERMINAL});
  BumpOwnerBindingRevision();

  // Proof is recorded only after C4's exact successor-PRESENTED operation.
  // A cancelled candidate's GUI composite can reach TERMINAL slightly later;
  // the same conditional cleanup is retried at that terminal callback.
  m_presentedGuiSdrCompletion = PresentedGuiSdrCompletion{successor.targetUse, newOwner};
  TryCompletePresentedGuiSdrPending();

  CLog::Log(LOGDEBUG,
            "OUTPUT-COORDINATOR-MUTATION operation={} oldOwner={} newOwner={} oldTarget={} "
            "newTarget={} predecessorRetirement=RETAINED",
            geometryOnly ? "gui-sdr-geometry-presented-replacement"
                         : "gui-sdr-presented-replacement",
            oldOwner.value, newOwner.value, predecessorTargetUse.targetGeneration.value,
            successor.targetUse.targetGeneration.value);
  return adopted;
}

VideoOutputShadowObservation VideoOutputShadowObserver::CommitPrepared(
    const PreparedVideoOutputShadowEvent& prepared, uint64_t currentQualificationGeneration,
    std::optional<PresentationTargetUseCorrelation> exactActiveTarget,
    std::optional<PresentationTargetUseCorrelation> exactCurrentCandidateTarget)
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
      m_timelineRequalification.reset();
      if (event.invalidationProvenance &&
          event.invalidationProvenance->coordinator.coordinatorLifetimeIdentity !=
              m_coordinator.LifetimeIdentity())
      {
        // The coordinator has since been reconstructed. The queued event owns
        // only its enqueue-time lifetime and cannot invalidate this new one.
        const auto actual = m_coordinator.GenerationState();
        const auto& expected = event.invalidationProvenance->coordinator;
        CLog::LogF(LOGDEBUG,
                   "AUTH_INVALIDATION state=STALE_COORDINATOR_LIFETIME "
                   "qualification={} expectedLifetime={} actualLifetime={} "
                   "expectedTransition={} actualTransition={} expectedOutput={} actualOutput={}",
                   event.qualificationGeneration, expected.coordinatorLifetimeIdentity.value,
                   actual.coordinatorLifetimeIdentity.value, expected.transitionGeneration,
                   actual.transitionGeneration, expected.outputGeneration, actual.outputGeneration);
        m_authorization.reset();
        m_currentCommand.reset();
        observation.classification = VideoOutputShadowClassification::STALE_INVALIDATION;
        observation.reason = VideoOutputShadowReason::NONE;
        observation.shouldLog = m_lastLoggedClassification != observation.classification;
        return observation;
      }
      if (event.invalidationProvenance)
      {
        const auto& expected = *event.invalidationProvenance;
        const auto actual = m_coordinator.GenerationState();
        const bool exactCoordinatorState = expected.Matches(m_coordinator);
        if (!exactCoordinatorState)
        {
          // A later request/promotion owns the changed coordinator state. Keep
          // its physical/output records and bindings; only retire the old
          // mailbox authorization carried by this invalidation.
          CLog::LogF(LOGDEBUG,
                     "AUTH_INVALIDATION state=STALE_COORDINATOR_RECORD "
                     "qualification={} expectedTransition={} actualTransition={} "
                     "expectedOutput={} actualOutput={} expectedActiveRole={} expectedPending={} "
                     "actualActiveRole={} actualPending={}",
                     event.qualificationGeneration, expected.coordinator.transitionGeneration,
                     actual.transitionGeneration, expected.coordinator.outputGeneration,
                     actual.outputGeneration, expected.active.has_value(),
                     expected.pending ? expected.pending->correlation.transitionGeneration : 0,
                     m_coordinator.GetActive().has_value(),
                     m_coordinator.GetPending() ? m_coordinator.GetPending()->transitionGeneration
                                                : 0);
          m_authorization.reset();
          m_currentCommand.reset();
          observation.classification = VideoOutputShadowClassification::STALE_INVALIDATION;
          observation.reason = VideoOutputShadowReason::NONE;
          observation.shouldLog = m_lastLoggedClassification != observation.classification;
          return observation;
        }
      }
      const auto activeBefore = m_coordinator.GetActive();
      const bool timelineRequalification =
          event.invalidationMode ==
          CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT_FOR_TIMELINE;
      const bool preserveCommittedAuthority =
          event.invalidationMode == CurrentOutputInvalidationMode::REQUALIFY_COMMITTED_OUTPUT ||
          timelineRequalification;
      const bool requalification =
          preserveCommittedAuthority &&
          activeBefore && activeBefore->IsDrawable() && activeBefore->targetUse &&
          exactActiveTarget && *activeBefore->targetUse == *exactActiveTarget;
      bool requalified{false};
      if (requalification)
      {
        const auto pending = m_coordinator.GetPending();
        const auto pendingCorrelation =
            pending ? m_coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
        requalified = m_coordinator.RequalifyActive();
        if (requalified)
        {
          if (pendingCorrelation)
            MarkCorrelationBindingsRetiring(*pendingCorrelation);
          m_requiresRequalification = true;
          if (timelineRequalification && event.invalidationProvenance)
            m_timelineRequalification = event.invalidationProvenance;
        }
      }

      if (!requalified && !preserveCommittedAuthority)
      {
        // Generic invalidation retains its existing teardown semantics. Native
        // owners may still report terminal events carrying tokens from this
        // coordinator lifetime.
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

        const auto pendingBefore = m_coordinator.GetPending();
        CLog::LogF(LOGDEBUG,
                   "AUTH_INVALIDATION state=APPLIED mode={} qualification={} "
                   "coordinatorLifetime={} transition={} output={} activation={} "
                   "resourceToken={} activeOwner={}",
                   static_cast<int>(event.invalidationMode), event.qualificationGeneration,
                   event.invalidationProvenance
                       ? event.invalidationProvenance->coordinator.coordinatorLifetimeIdentity.value
                       : m_coordinator.LifetimeIdentity().value,
                   m_coordinator.GenerationState().transitionGeneration,
                   m_coordinator.GenerationState().outputGeneration,
                   m_coordinator.GenerationState().activationAttemptGeneration,
                   m_coordinator.GenerationState().resourceTokenGeneration,
                   m_coordinator.GenerationState().activeOwnerGeneration);
        const auto activeCorrelation =
            activeBefore ? activeBefore->transitionProvenance : std::nullopt;
        const auto pendingCorrelation =
            pendingBefore ? m_coordinator.Correlate(pendingBefore->transitionGeneration)
                          : std::nullopt;
        CLog::Log(LOGDEBUG,
                  "OUTPUT-COORDINATOR-MUTATION operation=shadow-invalidation-reset "
                  "incoming={}:{} result=DISCARD_COORDINATOR activeOwner={} "
                  "activeCorrelation={}:{} pending={}/{}->0/-1",
                  pendingCorrelation ? pendingCorrelation->coordinatorLifetimeIdentity.value : 0,
                  pendingCorrelation ? pendingCorrelation->transitionGeneration : 0,
                  activeBefore ? activeBefore->ownerIdentity.value : 0,
                  activeCorrelation ? activeCorrelation->coordinatorLifetimeIdentity.value : 0,
                  activeCorrelation ? activeCorrelation->transitionGeneration : 0,
                  pendingBefore ? pendingBefore->transitionGeneration : 0,
                  pendingBefore ? static_cast<int>(pendingBefore->state) : -1);
        m_coordinator = VideoOutputCoordinator{m_coordinator.GenerationState()};
        m_requiresRequalification = false;
      }
      else if (preserveCommittedAuthority)
      {
        // Requalification can be temporarily unavailable when the committed physical target
        // is not currently admissible. Preserve the exact coordinator and owner-binding records
        // rather than falling through to generic discard. A later exact video command is forced
        // through the successor path; frame execution authority has already been revoked by
        // RenderManager independently of this deferred output reconciliation.
        m_requiresRequalification = true;
        CLog::LogF(LOGDEBUG,
                   "AUTH_INVALIDATION state=REQUALIFICATION_PENDING qualification={} "
                   "coordinatorLifetime={} transition={} output={} activeOwner={} "
                   "drawable={} exactTarget={}",
                   event.qualificationGeneration, m_coordinator.LifetimeIdentity().value,
                   m_coordinator.GenerationState().transitionGeneration,
                   m_coordinator.GenerationState().outputGeneration,
                   activeBefore ? activeBefore->ownerIdentity.value : 0,
                   activeBefore && activeBefore->IsDrawable(), requalification);
      }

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
  else if (!event.command->preparation &&
           event.command->authorization.owner !=
               OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST)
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
    else
    {
      const auto& commandMetadata = event.command->preparation;
      if (commandMetadata && commandMetadata->metadata.retainedRuntimeMetadata)
      {
        const auto* active = m_coordinator.GetDrawableActive();
        const auto& auth = event.command->authorization;
        if (!active || !exactActiveTarget || active->targetUse != exactActiveTarget ||
            (auth.targetUse && auth.targetUse != exactActiveTarget) ||
            event.command->candidatePreparationScope || event.command->candidateFrameAuthorization ||
            auth.owner != OutputAuthorizationOwner::PRESENTATION ||
            auth.rendererGeneration != active->authorization.rendererGeneration ||
            auth.displayGeneration != active->authorization.displayGeneration ||
            auth.settingsGeneration != active->authorization.settingsGeneration ||
            (!NeedsTimelineRebindWitness() &&
             (m_requiresRequalification || auth.identity.timelineGeneration !=
                  active->authorization.identity.timelineGeneration)) ||
            !HasSameVideoOutputContracts(active->contracts, built.contracts) ||
            !RetainedRuntimeMetadataMatchesActive(commandMetadata->metadata))
        {
          observation.classification = VideoOutputShadowClassification::REJECTED;
          observation.reason = VideoOutputShadowReason::STALE_CANDIDATE_PRESENTATION_TARGET;
          observation.shouldLog = true;
          return observation;
        }
      }
      bool exactCandidateVideoTargetSuccessor{false};
      const auto activeBeforeCandidateRequest = m_coordinator.GetActive();
      const bool sameActiveVideoContracts =
          activeBeforeCandidateRequest &&
          HasSameVideoOutputContracts(activeBeforeCandidateRequest->contracts, built.contracts);
      const auto& command = *event.command;
      const bool candidateVideoGui = command.candidatePreparationScope &&
                                     built.contracts.participants ==
                                         OutputParticipantComposition::VIDEO_GUI &&
                                     built.contracts.videoRenderTargetRequired;
      const bool candidateNamesDifferentTarget =
          sameActiveVideoContracts && candidateVideoGui &&
          (!activeBeforeCandidateRequest->targetUse || !command.authorization.targetUse ||
           *activeBeforeCandidateRequest->targetUse != *command.authorization.targetUse);
      if (candidateNamesDifferentTarget)
      {
        const auto& scope = *command.candidatePreparationScope;
        const auto& requestedTarget = command.authorization.targetUse;
        const bool scopeNamesRequestedTarget =
            scope.IsValid() && requestedTarget &&
            scope.presentationGeneration == requestedTarget->targetGeneration &&
            scope.presentationIdentity == requestedTarget->targetIdentity;
        const bool currentTargetWitnessMatches =
            scopeNamesRequestedTarget && exactCurrentCandidateTarget &&
            *exactCurrentCandidateTarget == *requestedTarget;
        if (!currentTargetWitnessMatches)
        {
          // Equivalent VIDEO_GUI contracts do not prove that a new physical target is current.
          // Reject a different candidate PTA identity unless RenderManager has independently
          // confirmed this exact scope/frame against the PREPARING target authority.
          observation.classification = VideoOutputShadowClassification::REJECTED;
          observation.reason = VideoOutputShadowReason::STALE_CANDIDATE_PRESENTATION_TARGET;
          observation.shouldLog =
              m_lastLoggedClassification != observation.classification ||
              m_lastLoggedReason != observation.reason;
          if (observation.shouldLog)
          {
            m_lastLoggedClassification = observation.classification;
            m_lastLoggedReason = observation.reason;
          }
          return observation;
        }
        exactCandidateVideoTargetSuccessor = true;
      }

      const auto& pendingCandidateSuccessor = m_coordinator.GetPending();
      if (pendingCandidateSuccessor && RoutinePredecessorFrameDuringCandidateSuccessor(
                                          *pendingCandidateSuccessor, *event.command,
                                          m_currentCommand))
      {
        // This command is valid for the physical predecessor's source progression, but its
        // render-target/output facts do not carry the candidate's exact preparation scope. It
        // cannot retarget or replace the already qualified successor correlation. Keep both the
        // pending coordinator record and current candidate command immutable; the candidate's
        // retained input lease owns the first eligible frame until output completion.
        observation.classification = VideoOutputShadowClassification::UNCHANGED;
        observation.reason = VideoOutputShadowReason::ROUTINE_PREDECESSOR_FRAME_DEFERRED;
        observation.transitionGeneration = pendingCandidateSuccessor->transitionGeneration;
        observation.correlation =
            m_coordinator.Correlate(pendingCandidateSuccessor->transitionGeneration);
        observation.shouldLog = false;
        return observation;
      }

      const auto activeBeforeBaseline = m_coordinator.GetActive();
      const auto pendingBeforeBaseline = m_coordinator.GetPending();
      const bool coordinatorEmpty = !activeBeforeBaseline && !pendingBeforeBaseline;
      if (coordinatorEmpty)
      {
        observation.classification = VideoOutputShadowClassification::NEW_AUTHORIZATION;
        if (!m_baselineAdoptionDecisionLogged)
        {
          const auto& baseline = m_existingPhysicalBaseline;
          const auto& authorization = event.command->authorization;
          const bool targetUseMatches = baseline && authorization.targetUse &&
                                        *authorization.targetUse == baseline->targetUse;
          const bool surfaceMatches =
              baseline && built.contracts.surface.encoding == baseline->surface.encoding &&
              built.contracts.surface.channelDepth == baseline->surface.channelDepth &&
              built.contracts.surface.range == baseline->surface.range;
          const auto* const adapterPreparation = event.command->preparation
                                                     ? &*event.command->preparation
                                                     : nullptr;
          const auto* const runtimeContracts = event.command->runtimeOutputContracts
                                                   ? &*event.command->runtimeOutputContracts
                                                   : nullptr;
          const bool guiPresent = adapterPreparation &&
                                  adapterPreparation->gui.preparedResourceGeneration != 0;
          const int guiEncoding = adapterPreparation
                                      ? static_cast<int>(adapterPreparation->gui.encoding)
                                  : runtimeContracts
                                      ? static_cast<int>(runtimeContracts->gui.encoding)
                                      : -1;
          const float guiReferenceWhiteNits = adapterPreparation
                                                  ? adapterPreparation->gui.sdrReferenceWhiteNits
                                              : runtimeContracts
                                                  ? runtimeContracts->gui.sdrReferenceWhiteNits
                                                  : 0.0F;
          const int guiRange = adapterPreparation
                                   ? static_cast<int>(adapterPreparation->gui.range)
                               : runtimeContracts
                                   ? static_cast<int>(runtimeContracts->gui.range)
                                   : -1;
          const uint64_t guiResourceGeneration =
              adapterPreparation ? adapterPreparation->gui.preparedResourceGeneration : 0;
          const char* metadataRequirement =
              adapterPreparation
                  ? adapterPreparation->metadata.kind == OutputMetadataPreparationKind::NATIVE_SDR
                        ? "NATIVE_SDR"
                        : "PREPARED_RESOURCE"
                  : runtimeContracts ? "RUNTIME_OUTPUT_CONTRACT" : "ABSENT";
          const int metadataEncoding = adapterPreparation
                                           ? static_cast<int>(adapterPreparation->metadata.encoding)
                                       : runtimeContracts
                                           ? static_cast<int>(runtimeContracts->metadata.encoding)
                                           : -1;
          const int metadataPrimaries = adapterPreparation
                                            ? static_cast<int>(adapterPreparation->metadata.primaries)
                                        : runtimeContracts
                                            ? static_cast<int>(runtimeContracts->metadata.primaries)
                                            : -1;
          const int metadataTransfer = adapterPreparation
                                           ? static_cast<int>(adapterPreparation->metadata.transfer)
                                       : runtimeContracts
                                           ? static_cast<int>(runtimeContracts->metadata.transfer)
                                           : -1;
          const int metadataRange = adapterPreparation
                                        ? static_cast<int>(adapterPreparation->metadata.range)
                                    : runtimeContracts
                                        ? static_cast<int>(runtimeContracts->metadata.range)
                                        : -1;
          const uint64_t metadataResourceGeneration =
              adapterPreparation ? adapterPreparation->metadata.preparedResourceGeneration : 0;
          CLog::Log(
              LOGDEBUG,
              "BASELINE-ADOPT stage=ENTER coordinatorActivePresent={} runtimePresent={} "
              "runtimeOwner={} runtimeGeneration={} swapchainGeneration={} executionGeneration={} "
              "presentationActivePresent={} presentationGeneration={} surfaceId={} "
              "drawableGeneration={} surfacePresent={} surfaceEncoding={} surfaceDepth={} "
              "surfaceRange={} runtimeOutputTargetPresent={} guiPresent={} guiEncoding={} "
              "guiReferenceWhiteNits={} guiRange={} guiResourceGeneration={} "
              "metadataRequirement={} metadataEncoding={} metadataPrimaries={} "
              "metadataTransfer={} metadataRange={} metadataResourceGeneration={} "
              "qualification={} baselinePresent={} targetUseMatches={} surfaceMatches={}",
              activeBeforeBaseline.has_value(), baseline.has_value(),
              baseline ? baseline->runtimeOwner.value : 0,
              baseline ? baseline->runtimeGeneration : 0,
              baseline ? baseline->swapchainGeneration : 0,
              baseline ? baseline->executionContextGeneration : 0,
              baseline && baseline->targetUse.IsValid(),
              baseline ? baseline->targetUse.targetGeneration.value : 0,
              baseline ? baseline->targetUse.targetIdentity.surface.generation : 0,
              baseline ? baseline->targetUse.targetIdentity.drawable.value : 0,
              baseline && baseline->surface.IsValid(),
              baseline ? static_cast<int>(baseline->surface.encoding) : -1,
              baseline ? baseline->surface.channelDepth : 0,
              baseline && baseline->surface.range ? static_cast<int>(*baseline->surface.range) : -1,
              baseline && baseline->runtimeGeneration != 0, guiPresent, guiEncoding,
              guiReferenceWhiteNits, guiRange, guiResourceGeneration, metadataRequirement,
              metadataEncoding, metadataPrimaries, metadataTransfer, metadataRange,
              metadataResourceGeneration, event.qualificationGeneration, baseline.has_value(),
              targetUseMatches, surfaceMatches);

          const char* rejectReason = nullptr;
          if (activeBeforeBaseline)
            rejectReason = "COORDINATOR_ALREADY_ACTIVE";
          else if (pendingBeforeBaseline)
            rejectReason = "COORDINATOR_ALREADY_PENDING";
          else if (!baseline)
            rejectReason = "NO_STAGED_PHYSICAL_BASELINE";
          else if (!authorization.targetUse)
            rejectReason = "AUTHORIZATION_HAS_NO_PRESENTATION_TARGET";
          else if (!targetUseMatches)
            rejectReason = "PRESENTATION_TARGET_MISMATCH";
          else if (!surfaceMatches)
            rejectReason = "SURFACE_CONTRACT_MISMATCH";
          // No staged physical baseline is the ordinary state on GL and before a first native
          // presentation; only a contradicting baseline is a warning.
          if (rejectReason)
          {
            const bool noBaselineYet = !activeBeforeBaseline && !pendingBeforeBaseline && !baseline;
            CLog::Log(noBaselineYet ? LOGDEBUG : LOGWARNING,
                      "BASELINE-ADOPT stage=REJECT reason={}", rejectReason);
          }
          m_baselineAdoptionDecisionLogged = true;
        }

        if (m_existingPhysicalBaseline &&
            (!event.command->authorization.targetUse ||
             *event.command->authorization.targetUse != m_existingPhysicalBaseline->targetUse ||
             built.contracts.surface.encoding != m_existingPhysicalBaseline->surface.encoding ||
             built.contracts.surface.channelDepth !=
                 m_existingPhysicalBaseline->surface.channelDepth ||
             built.contracts.surface.range != m_existingPhysicalBaseline->surface.range))
        {
          observation.classification = VideoOutputShadowClassification::REJECTED;
          observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
        }

        if (!activeBeforeBaseline && !pendingBeforeBaseline && m_existingPhysicalBaseline &&
            event.command->authorization.targetUse &&
            *event.command->authorization.targetUse == m_existingPhysicalBaseline->targetUse &&
            built.contracts.surface.encoding == m_existingPhysicalBaseline->surface.encoding &&
            built.contracts.surface.channelDepth ==
                m_existingPhysicalBaseline->surface.channelDepth &&
            built.contracts.surface.range == m_existingPhysicalBaseline->surface.range)
        {
          // REJECTED is the observation's default state. Clear that provisional
          // rejection before using it to gate the fallible allocation/adoption
          // steps below.
          observation.classification = VideoOutputShadowClassification::UNCHANGED;
          auto surfaceToken = m_coordinator.AllocateResourceToken();
          auto outputTargetToken = m_coordinator.AllocateResourceToken();
          if (!surfaceToken || !outputTargetToken)
          {
            CLog::Log(LOGWARNING,
                      "BASELINE-ADOPT stage=REJECT reason=RESOURCE_TOKEN_ALLOCATION_FAILED");
            observation.classification = VideoOutputShadowClassification::REJECTED;
            observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
          }
          else
          {
            try
            {
              m_ownerBindings.reserve(m_ownerBindings.size() + 5);
            }
            catch (...)
            {
              CLog::Log(LOGWARNING,
                        "BASELINE-ADOPT stage=REJECT reason=OWNER_BINDING_ALLOCATION_FAILED");
              observation.classification = VideoOutputShadowClassification::REJECTED;
              observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
            }
            if (observation.classification != VideoOutputShadowClassification::REJECTED)
            {
              OutputResourceTokens resources;
              resources.surface = *surfaceToken;
              resources.metadata = OutputResourceRequirement::NotRequired();
              resources.target = OutputResourceRequirement::NotRequired();
              resources.runtimeOutputTarget = OutputResourceRequirement::Ready(*outputTargetToken);
              resources.gui = OutputResourceRequirement::NotRequired();
              const auto adopted = m_coordinator.AdoptExistingOutputBaseline(
                  *event.command->authorization.targetUse, built.contracts, resources);
              if (adopted.code != OutputCoordinatorResultCode::ADOPTED_BASELINE)
              {
                CLog::Log(
                    LOGWARNING,
                    "BASELINE-ADOPT stage=REJECT reason=COORDINATOR_ADOPTION_FAILED status={}",
                    static_cast<int>(adopted.code));
                observation.classification = VideoOutputShadowClassification::REJECTED;
                observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
              }
              else
              {
                const auto owner = m_coordinator.GetActive()->ownerIdentity;
                const auto& facts = *m_existingPhysicalBaseline;
                m_ownerBindings.push_back(
                    {std::nullopt, owner, OutputResourceKind::SURFACE,
                     OutputResourceRequirement::Ready(*surfaceToken), facts.swapchainGeneration,
                     facts.runtimeOwner, facts.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
                m_ownerBindings.push_back({std::nullopt, owner, OutputResourceKind::METADATA,
                                           OutputResourceRequirement::NotRequired(), std::nullopt,
                                           std::nullopt, std::nullopt,
                                           OutputOwnerBindingLifecycle::TERMINAL});
                m_ownerBindings.push_back({std::nullopt, owner, OutputResourceKind::RENDER_TARGET,
                                           OutputResourceRequirement::NotRequired(), std::nullopt,
                                           std::nullopt, std::nullopt,
                                           OutputOwnerBindingLifecycle::TERMINAL});
                m_ownerBindings.push_back(
                    {std::nullopt, owner, OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                     OutputResourceRequirement::Ready(*outputTargetToken), facts.runtimeGeneration,
                     facts.runtimeOwner, facts.runtimeOwner, OutputOwnerBindingLifecycle::ACTIVE});
                m_ownerBindings.push_back({std::nullopt, owner, OutputResourceKind::GUI_COMPOSITE,
                                           OutputResourceRequirement::NotRequired(), std::nullopt,
                                           std::nullopt, std::nullopt,
                                           OutputOwnerBindingLifecycle::TERMINAL});
                m_existingPhysicalBaseline.reset();
                BumpOwnerBindingRevision();
                CLog::Log(LOGDEBUG,
                          "OUTPUT-COORDINATOR-MUTATION operation=adopt-baseline activeOwner=0->{}",
                          owner.value);
              }
            }
          }
        }
        if (observation.classification == VideoOutputShadowClassification::REJECTED)
        {
          observation.shouldLog = true;
        }
        else
        {
          // Continue below: a real successor may differ in logical environment facts, while an
          // equivalent command will rebind the just-adopted active baseline without activation.
        }
        if (observation.classification != VideoOutputShadowClassification::REJECTED)
        {
          const auto pendingBeforeRequest = m_coordinator.GetPending();
          const auto pendingCorrelationBeforeRequest =
              pendingBeforeRequest
                  ? m_coordinator.Correlate(pendingBeforeRequest->transitionGeneration)
                  : std::nullopt;
          const auto requested = m_coordinator.Request(
              event.command->authorization, built.contracts, 0, m_requiresRequalification);
          const auto active = m_coordinator.GetActive();
          const auto pendingAfterRequest = m_coordinator.GetPending();
          CLog::LogF(
              LOGDEBUG,
              "OUTPUT-COORDINATOR-MUTATION operation=request-pending origin=BASELINE_REBIND "
              "reason={} caller=VideoOutputShadowObserver::CommitPrepared source={}:{}:{} "
              "handle={} mailbox={} qualification={} activeOwner={} activeCorrelation={}:{} "
              "pendingBefore={}:{} roleBefore={} pendingAfter={}:{} roleAfter={} "
              "result={} transition={} outputGeneration={} requestCorrelation={}:{}",
              m_requiresRequalification ? "EXPLICIT_REQUALIFICATION" : "BASELINE_COMMAND",
              event.command->authorization.identity.epoch,
              event.command->authorization.identity.sequence,
              event.command->authorization.identity.timelineGeneration,
              event.command->authorization.handle.ToString(), event.command->mailboxGeneration,
              event.qualificationGeneration, active ? active->ownerIdentity.value : 0,
              active && active->transitionProvenance
                  ? active->transitionProvenance->coordinatorLifetimeIdentity.value
                  : 0,
              active && active->transitionProvenance
                  ? active->transitionProvenance->transitionGeneration
                  : 0,
              pendingCorrelationBeforeRequest
                  ? pendingCorrelationBeforeRequest->coordinatorLifetimeIdentity.value
                  : 0,
              pendingCorrelationBeforeRequest
                  ? pendingCorrelationBeforeRequest->transitionGeneration
                  : 0,
              pendingBeforeRequest ? static_cast<int>(pendingBeforeRequest->state) : -1,
              requested.correlation ? requested.correlation->coordinatorLifetimeIdentity.value : 0,
              requested.correlation ? requested.correlation->transitionGeneration : 0,
              pendingAfterRequest ? static_cast<int>(pendingAfterRequest->state) : -1,
              static_cast<int>(requested.code), requested.transitionGeneration,
              requested.outputGeneration.value_or(0),
              requested.correlation ? requested.correlation->coordinatorLifetimeIdentity.value : 0,
              requested.correlation ? requested.correlation->transitionGeneration : 0);
          const bool reboundActive = active && !m_coordinator.GetPending() &&
                                     requested.code == OutputCoordinatorResultCode::REBOUND_ACTIVE;
          if (requested.code != OutputCoordinatorResultCode::REQUESTED && !reboundActive)
          {
            observation.classification = VideoOutputShadowClassification::REJECTED;
            observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
          }
          else
          {
            observation.classification = reboundActive
                                             ? VideoOutputShadowClassification::UNCHANGED
                                             : VideoOutputShadowClassification::NEW_AUTHORIZATION;
            observation.transitionGeneration = requested.transitionGeneration;
            observation.correlation = requested.correlation;
            if (requested.code == OutputCoordinatorResultCode::REQUESTED)
              observation.coordinatorRequest = requested;
            m_authorization = event.command->authorization;
            m_currentCommand = event.command;
            m_requiresRequalification = false;
            m_timelineRequalification.reset();
            if (reboundActive)
              observation.shouldLog = false;
            else
              observation.shouldLog =
                  m_lastLoggedClassification != observation.classification ||
                  m_lastLoggedReason != observation.reason;
          }
        }
      }
      else if (event.command->authorization.owner ==
               OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST)
      {
        return CommitRuntimeOutputCandidate(std::move(observation), event,
                                            currentQualificationGeneration,
                                            built.contracts);
      }
      else if (m_coordinator.GetPending() &&
               HasSameVideoOutputContracts(m_coordinator.GetPending()->contracts, built.contracts) &&
               !CandidateFrameSupersedesPendingAuthorization(*m_coordinator.GetPending(),
                                                             *event.command, m_currentCommand))
      {
        observation.classification = VideoOutputShadowClassification::UNCHANGED;
        m_authorization = event.command->authorization;
        m_currentCommand = event.command;
        observation.transitionGeneration = m_coordinator.GetPending()->transitionGeneration;
        observation.correlation = m_coordinator.Correlate(*observation.transitionGeneration);
        if (observation.correlation)
        {
          OutputCoordinatorResult request{OutputCoordinatorResultCode::REQUESTED,
                                          *observation.transitionGeneration};
          request.correlation = observation.correlation;
          observation.coordinatorRequest = request;
        }
        observation.shouldLog = false;
      }
      else
      {
        const auto previousPending = m_coordinator.GetPending();
        const auto previousCorrelation =
            previousPending ? m_coordinator.Correlate(previousPending->transitionGeneration)
                            : std::nullopt;
        const bool replacing = previousPending.has_value();
        const auto activeBeforeRequest = m_coordinator.GetActive();
        const bool sameSemanticContracts =
            activeBeforeRequest &&
            HasSameVideoOutputContracts(activeBeforeRequest->contracts, built.contracts);
        const bool metadataPhysicalReplacement =
            sameSemanticContracts &&
            !MetadataPhysicalPreparationMatchesActive(event.command->preparation->metadata);
        // Replacing a pending successor with its exact candidate frame keeps it a successor; it must
        // not fall into the active-equivalence rebind path.
        const bool candidateTakeover =
            previousPending &&
            CandidateFrameSupersedesPendingAuthorization(*previousPending, *event.command,
                                                         m_currentCommand);
        // A timeline change revokes frame execution, not an unchanged committed output.
        // Require the same exact drawable predecessor at invalidation and command commit.
        // A command may precede frame target-use admission; do not fabricate its targetUse.
        const auto& authorization = event.command->authorization;
        const bool sameTargetTimelineRebind =
            NeedsTimelineRebindWitness() && sameSemanticContracts && !metadataPhysicalReplacement &&
            !previousPending && !event.command->candidatePreparationScope &&
            !event.command->candidateFrameAuthorization &&
            authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
            activeBeforeRequest->authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
            authorization.identity.timelineGeneration >
                activeBeforeRequest->authorization.identity.timelineGeneration &&
            authorization.rendererGeneration == activeBeforeRequest->authorization.rendererGeneration &&
            authorization.displayGeneration == activeBeforeRequest->authorization.displayGeneration &&
            authorization.settingsGeneration == activeBeforeRequest->authorization.settingsGeneration &&
            ((built.contracts.surface.encoding == OutputSurfaceEncoding::SDR &&
              built.contracts.gui.encoding == GuiCompositeEncoding::SDR_DIRECT &&
              event.command->preparation->metadata.kind == OutputMetadataPreparationKind::NATIVE_SDR) ||
             (built.contracts.surface.encoding == OutputSurfaceEncoding::PQ &&
              built.contracts.gui.encoding == GuiCompositeEncoding::SDR_IN_PQ &&
              event.command->preparation->metadata.retainedRuntimeMetadata &&
              RetainedRuntimeMetadataMatchesActive(event.command->preparation->metadata))) &&
            built.contracts.participants == OutputParticipantComposition::VIDEO_GUI &&
            built.contracts.videoRenderTargetRequired &&
            m_coordinator.GetDrawableActive() && activeBeforeRequest->resources.runtimeOutputTarget &&
            activeBeforeRequest->resources.runtimeOutputTarget->HasToken() && exactActiveTarget &&
            activeBeforeRequest->targetUse == exactActiveTarget &&
            (!authorization.targetUse || authorization.targetUse == exactActiveTarget) &&
            m_timelineRequalification->coordinator.coordinatorLifetimeIdentity ==
                m_coordinator.LifetimeIdentity() &&
            m_timelineRequalification->active ==
                CurrentOutputInvalidationProvenance::Capture(m_coordinator).active;
        const bool forceSuccessor =
            (m_requiresRequalification && !sameTargetTimelineRebind) ||
            metadataPhysicalReplacement || candidateTakeover ||
            exactCandidateVideoTargetSuccessor;
        if (event.command->preparation->metadata.retainedRuntimeMetadata && forceSuccessor)
        {
          observation.classification = VideoOutputShadowClassification::REJECTED;
          observation.reason = VideoOutputShadowReason::STALE_CANDIDATE_PRESENTATION_TARGET;
          observation.shouldLog = true;
          return observation;
        }
        const auto pendingRoleBefore = previousPending ? static_cast<int>(previousPending->state) : -1;
        const auto requested =
            m_coordinator.Request(event.command->authorization, built.contracts, 0, forceSuccessor);
        const auto pendingAfterRequest = m_coordinator.GetPending();
        const auto activeAfterRequest = m_coordinator.GetActive();
        CLog::LogF(LOGDEBUG,
                   "OUTPUT-COORDINATOR-MUTATION operation=request-pending "
                   "origin=ADAPTER_PREPARATION_COMMIT reason={} caller=VideoOutputShadowObserver::CommitPrepared "
                   "source={}:{}:{} handle={} mailbox={} qualification={} activeOwner={} "
                   "activeCorrelation={}:{} pendingBefore={}:{} roleBefore={} pendingAfter={}:{} "
                   "roleAfter={} result={} transition={} outputGeneration={} requestCorrelation={}:{}",
                   sameTargetTimelineRebind ? "TIMELINE_REBIND_ACTIVE" :
                   m_requiresRequalification ? "EXPLICIT_REQUALIFICATION" :
                   metadataPhysicalReplacement ? "METADATA_PHYSICAL_REPLACEMENT" :
                                                  "ADAPTER_PREPARATION_OR_CONTRACT_CHANGE",
                   event.command->authorization.identity.epoch,
                   event.command->authorization.identity.sequence,
                   event.command->authorization.identity.timelineGeneration,
                   event.command->authorization.handle.ToString(), event.command->mailboxGeneration,
                   event.qualificationGeneration,
                   activeAfterRequest ? activeAfterRequest->ownerIdentity.value : 0,
                   activeAfterRequest && activeAfterRequest->transitionProvenance
                       ? activeAfterRequest->transitionProvenance->coordinatorLifetimeIdentity.value
                       : 0,
                   activeAfterRequest && activeAfterRequest->transitionProvenance
                       ? activeAfterRequest->transitionProvenance->transitionGeneration
                       : 0,
                   previousCorrelation ? previousCorrelation->coordinatorLifetimeIdentity.value : 0,
                   previousCorrelation ? previousCorrelation->transitionGeneration : 0,
                   pendingRoleBefore,
                   requested.correlation ? requested.correlation->coordinatorLifetimeIdentity.value
                                         : 0,
                   requested.correlation ? requested.correlation->transitionGeneration : 0,
                   pendingAfterRequest ? static_cast<int>(pendingAfterRequest->state) : -1,
                   static_cast<int>(requested.code), requested.transitionGeneration,
                   requested.outputGeneration.value_or(0),
                   requested.correlation ? requested.correlation->coordinatorLifetimeIdentity.value
                                         : 0,
                   requested.correlation ? requested.correlation->transitionGeneration : 0);
        if (requested.code == OutputCoordinatorResultCode::REQUESTED && activeBeforeRequest)
        {
          const auto& activeContracts = activeBeforeRequest->contracts;
          const bool sameSurface =
              HasSamePhysicalOutputSurfaceContract(activeContracts.surface, built.contracts.surface);
          const bool sameMetadata =
              HasSameOutputImageDescriptionContract(activeContracts.metadata, built.contracts.metadata);
          const bool sameParticipants = activeContracts.participants == built.contracts.participants;
          const bool sameTargetRequirement =
              activeContracts.videoRenderTargetRequired == built.contracts.videoRenderTargetRequired;
          const bool sameOutputExtent = activeContracts.outputWidth == built.contracts.outputWidth &&
                                        activeContracts.outputHeight == built.contracts.outputHeight;
          const bool sameExecutionContext =
              activeContracts.executionContextGeneration == built.contracts.executionContextGeneration;
          const bool sameTarget = !built.contracts.videoRenderTargetRequired ||
                                  HasSameVideoRenderTargetContract(activeContracts.target,
                                                                  built.contracts.target);
          const bool sameGui =
              HasSameGuiCompositeContract(activeContracts.gui, built.contracts.gui);
          const char* firstDifference =
              !sameSurface ? "SURFACE" :
              !sameMetadata ? "METADATA" :
              !sameParticipants ? "PARTICIPANTS" :
              !sameTargetRequirement ? "VIDEO_TARGET_REQUIREMENT" :
              !sameOutputExtent ? "OUTPUT_EXTENT" :
              !sameExecutionContext ? "EXECUTION_CONTEXT" :
              !sameTarget ? "VIDEO_TARGET" :
              !sameGui ? "GUI_COMPOSITE" :
              m_requiresRequalification ? "EXPLICIT_REQUALIFICATION" :
              metadataPhysicalReplacement ? "METADATA_PHYSICAL_BINDING" : "NONE";

          const auto& activeMetadata = activeBeforeRequest->resources.metadata;
          const auto activeMetadataBinding = std::find_if(
              m_ownerBindings.rbegin(), m_ownerBindings.rend(), [&](const auto& binding)
              {
                return binding.currentOwner == activeBeforeRequest->ownerIdentity &&
                       binding.kind == OutputResourceKind::METADATA &&
                       binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
              });
          CLog::LogF(
              LOGDEBUG,
              "OUTPUT-SHADOW-SUCCESSOR reason={} firstDifference={} forced={} "
              "requiresRequalification={} metadataPhysicalReplacement={} "
              "activeOwner={} activeTransition={} activeCorrelation={}:{} "
              "requestedCorrelation={}:{} metadataRequestKind={} metadataRequestGeneration={} "
              "activeMetadataState={} activeMetadataToken={} bindingPresent={} bindingToken={} "
              "bindingResourceGeneration={} bindingOwnerInstance={} "
              "contracts={}/{}/{}/{}/{}/{}/{}/{}",
              !sameSurface || !sameMetadata || !sameParticipants || !sameTargetRequirement ||
                      !sameOutputExtent || !sameExecutionContext || !sameTarget || !sameGui
                  ? "CONTRACT_CHANGED"
                  : firstDifference,
              firstDifference, forceSuccessor, m_requiresRequalification,
              metadataPhysicalReplacement, activeBeforeRequest->ownerIdentity.value,
              activeBeforeRequest->transitionGeneration,
              activeBeforeRequest->transitionProvenance
                  ? activeBeforeRequest->transitionProvenance->coordinatorLifetimeIdentity.value
                  : 0,
              activeBeforeRequest->transitionProvenance
                  ? activeBeforeRequest->transitionProvenance->transitionGeneration
                  : 0,
              requested.correlation ? requested.correlation->coordinatorLifetimeIdentity.value : 0,
              requested.correlation ? requested.correlation->transitionGeneration : 0,
              static_cast<int>(event.command->preparation->metadata.kind),
              event.command->preparation->metadata.preparedResourceGeneration,
              static_cast<int>(activeMetadata.state),
              activeMetadata.token ? activeMetadata.token->generation : 0,
              activeMetadataBinding != m_ownerBindings.rend(),
              activeMetadataBinding != m_ownerBindings.rend() &&
                      activeMetadataBinding->requirement.token
                  ? activeMetadataBinding->requirement.token->generation
                  : 0,
              activeMetadataBinding != m_ownerBindings.rend()
                  ? activeMetadataBinding->ownerResourceGeneration.value_or(0)
                  : 0,
              activeMetadataBinding != m_ownerBindings.rend() &&
                      activeMetadataBinding->ownerInstanceIdentity
                  ? activeMetadataBinding->ownerInstanceIdentity->value
                  : 0,
              sameSurface, sameMetadata, sameParticipants, sameTargetRequirement, sameOutputExtent,
              sameExecutionContext, sameTarget, sameGui);
        }
        const auto active = m_coordinator.GetActive();
        const bool reboundActive =
            !forceSuccessor && active && !m_coordinator.GetPending() &&
            requested.transitionGeneration == active->transitionGeneration &&
            (requested.code == OutputCoordinatorResultCode::REBOUND_ACTIVE ||
             requested.code == OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING);
        if (requested.code != OutputCoordinatorResultCode::REQUESTED &&
            requested.code != OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING &&
            !reboundActive)
        {
          observation.classification = VideoOutputShadowClassification::REJECTED;
          observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
        }
        else
        {
          if (requested.cancelledTransitionGeneration && previousCorrelation)
            MarkCorrelationBindingsRetiring(*previousCorrelation);
          observation.classification = reboundActive ? VideoOutputShadowClassification::UNCHANGED
                                       : replacing
                                           ? VideoOutputShadowClassification::CONTRACT_CHANGED
                                           : VideoOutputShadowClassification::NEW_AUTHORIZATION;
          observation.transitionGeneration = requested.transitionGeneration;
          observation.correlation = requested.correlation;
          // Replacing an older pending transition can successfully create a new
          // pending request. Preserve its real result and cancellation provenance,
          // but never advertise a cancellation that merely rebound ACTIVE output.
          const bool replacementPendingRequested =
              requested.code == OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING &&
              !reboundActive && requested.cancelledTransitionGeneration &&
              *requested.cancelledTransitionGeneration != requested.transitionGeneration &&
              requested.correlation && requested.correlation->IsValid() &&
              pendingAfterRequest &&
              pendingAfterRequest->transitionGeneration == requested.transitionGeneration &&
              m_coordinator.Correlate(requested.transitionGeneration) ==
                  requested.correlation;
          if (requested.code == OutputCoordinatorResultCode::REQUESTED ||
              replacementPendingRequested)
            observation.coordinatorRequest = requested;
          m_authorization = event.command->authorization;
          m_currentCommand = event.command;
          m_requiresRequalification = false;
          m_timelineRequalification.reset();
          if (!reboundActive)
            static_cast<void>(TryMarkCoordinatorReady());
        }
        observation.shouldLog = m_lastLoggedClassification != observation.classification ||
                                m_lastLoggedReason != observation.reason;
      }
    }
  }

  if (observation.shouldLog)
  {
    m_lastLoggedClassification = observation.classification;
    m_lastLoggedReason = observation.reason;
  }
  return observation;
}

VideoOutputShadowObservation VideoOutputShadowObserver::CommitRuntimeOutputCandidate(
    VideoOutputShadowObservation observation,
    const CurrentOutputMailboxEvent& event,
    uint64_t currentQualificationGeneration,
    const VideoOutputContracts& contracts)
{
  const auto& command = *event.command;
  const auto& scope = *command.runtimeOutputCandidateScope;
  const auto& pending = m_coordinator.GetPending();
  if (pending && pending->state == PendingOutputState::READY &&
      m_currentCommand && m_currentCommand->runtimeOutputCandidateScope == scope &&
      m_currentCommand->runtimeOutputContracts &&
      HasSameVideoOutputContracts(*m_currentCommand->runtimeOutputContracts, contracts) &&
      m_coordinator.Correlate(pending->transitionGeneration))
  {
    observation.classification = VideoOutputShadowClassification::UNCHANGED;
    observation.transitionGeneration = pending->transitionGeneration;
    observation.correlation = m_coordinator.Correlate(pending->transitionGeneration);
    observation.shouldLog = false;
    return observation;
  }

  if (!m_coordinator.GetActive())
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
    observation.shouldLog = true;
    return observation;
  }

  const auto previousPending = m_coordinator.GetPending();
  const auto previousCorrelation =
      previousPending ? m_coordinator.Correlate(previousPending->transitionGeneration)
                      : std::nullopt;
  // Semantic request equality is not physical candidate equality.
  // An environment-invalidated runtime may be replaced by another runtime
  // carrying the same request and output contracts. Its prepared resources
  // must never inherit the obsolete candidate's correlation.
  const bool replacingRuntimeCandidateScope =
      previousPending && previousCorrelation && m_currentCommand &&
      m_currentCommand->runtimeOutputCandidateScope &&
      *m_currentCommand->runtimeOutputCandidateScope != scope &&
      (previousPending->state == PendingOutputState::REQUESTED ||
       previousPending->state == PendingOutputState::READY) &&
      !previousPending->destructiveActivation &&
      !m_coordinator.HasPreparedActivation();

  if (replacingRuntimeCandidateScope)
  {
    MarkCorrelationBindingsRetiring(*previousCorrelation);
    m_coordinator.CancelPendingForReplacement();
    if (m_cancelledRuntimeCandidate &&
        m_cancelledRuntimeCandidate->correlation == *previousCorrelation)
      m_cancelledRuntimeCandidate.reset();

    CLog::Log(LOGINFO,
              "RUNTIME-OUTPUT-CANDIDATE state=SCOPE_SUPERSEDED "
              "correlation={}:{} previousOwner={} successorOwner={}",
              previousCorrelation->coordinatorLifetimeIdentity.value,
              previousCorrelation->transitionGeneration,
              m_currentCommand->runtimeOutputCandidateScope->runtimeCandidateOwner.value,
              scope.runtimeCandidateOwner.value);
  }

  const auto requested = m_coordinator.Request(command.authorization, contracts, 0, true);
  const auto pendingAfterRequest = m_coordinator.GetPending();
  const auto activeAfterRequest = m_coordinator.GetActive();
  CLog::LogF(LOGDEBUG,
             "OUTPUT-COORDINATOR-MUTATION operation=request-pending "
             "origin=RUNTIME_OUTPUT_CANDIDATE reason=RUNTIME_CANDIDATE_REPLACEMENT "
             "caller=VideoOutputShadowObserver::CommitRuntimeOutputCandidate source={}:{}:{} "
             "handle={} mailbox={} qualification={} activeOwner={} pendingBefore={}:{} "
             "pendingAfter={}:{} roleAfter={} result={} transition={} outputGeneration={} "
             "requestCorrelation={}:{}",
             command.authorization.identity.epoch, command.authorization.identity.sequence,
             command.authorization.identity.timelineGeneration,
             command.authorization.handle.ToString(), command.mailboxGeneration,
             event.qualificationGeneration,
             activeAfterRequest ? activeAfterRequest->ownerIdentity.value : 0,
             previousCorrelation ? previousCorrelation->coordinatorLifetimeIdentity.value : 0,
             previousCorrelation ? previousCorrelation->transitionGeneration : 0,
             requested.correlation ? requested.correlation->coordinatorLifetimeIdentity.value : 0,
             requested.correlation ? requested.correlation->transitionGeneration : 0,
             pendingAfterRequest ? static_cast<int>(pendingAfterRequest->state) : -1,
             static_cast<int>(requested.code), requested.transitionGeneration,
             requested.outputGeneration.value_or(0),
             requested.correlation ? requested.correlation->coordinatorLifetimeIdentity.value : 0,
             requested.correlation ? requested.correlation->transitionGeneration : 0);
  if ((requested.code != OutputCoordinatorResultCode::REQUESTED &&
       requested.code != OutputCoordinatorResultCode::CANCELLED_OLDER_PENDING) ||
      !requested.correlation)
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
    observation.shouldLog = true;
    return observation;
  }
  if (previousCorrelation && requested.cancelledTransitionGeneration)
    MarkCorrelationBindingsRetiring(*previousCorrelation);

  observation.classification = previousPending ? VideoOutputShadowClassification::CONTRACT_CHANGED
                                               : VideoOutputShadowClassification::NEW_AUTHORIZATION;
  observation.transitionGeneration = requested.transitionGeneration;
  observation.correlation = requested.correlation;
  observation.coordinatorRequest = requested;
  m_authorization = command.authorization;
  m_currentCommand = command;
  m_requiresRequalification = false;
  m_timelineRequalification.reset();

  // The exact staged native candidate provides S and the persistent runtime output owner;
  // metadata and GUI bindings are then attached to the same opaque coordinator correlation.
  auto status = RegisterRuntimeOutputOwnersCandidate(*requested.correlation,
                                                       scope.runtimeCandidateOwner);
  if (status == OutputOwnerBindingStatus::BOUND || status == OutputOwnerBindingStatus::DUPLICATE ||
      status == OutputOwnerBindingStatus::NOT_REQUIRED ||
      status == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE ||
      status == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET)
  {
    status = ReportMetadataOwnerReady(*requested.correlation,
                                      scope.imageDescriptionResourceGeneration != 0
                                          ? std::optional{scope.imageDescriptionResourceGeneration}
                                          : std::nullopt);
  }
  if (status == OutputOwnerBindingStatus::BOUND || status == OutputOwnerBindingStatus::DUPLICATE ||
      status == OutputOwnerBindingStatus::NOT_REQUIRED ||
      status == OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE ||
      status == OutputOwnerBindingStatus::WAITING_FOR_RENDER_TARGET)
  {
    status = ReportGuiOwnerReady(*requested.correlation,
                                 GuiCompositeResourceIdentity{scope.runtimeGeneration,
                                                              scope.runtimeCandidateOwner});
  }
  const auto& resultingPending = m_coordinator.GetPending();
  if ((status != OutputOwnerBindingStatus::BOUND &&
       status != OutputOwnerBindingStatus::DUPLICATE &&
       status != OutputOwnerBindingStatus::NOT_REQUIRED) || !resultingPending ||
      m_coordinator.Correlate(resultingPending->transitionGeneration) != requested.correlation ||
      resultingPending->state != PendingOutputState::READY)
  {
    CLog::Log(LOGWARNING,
              "RUNTIME-OUTPUT-CANDIDATE state=ADMISSION_INCOMPLETE "
              "owner={} correlation={}:{} bindingStatus={} pendingState={}",
              scope.runtimeCandidateOwner.value,
              requested.correlation->coordinatorLifetimeIdentity.value,
              requested.correlation->transitionGeneration,
              static_cast<int>(status),
              resultingPending ? static_cast<int>(resultingPending->state) : -1);

    // Admission has already acquired coordinator resources. A
    // reversible rejected candidate must not leave its pending
    // transaction available to a different physical runtime.
    //
    // Preserve active physical truth and any reserved or destructive
    // activation. Native resource destruction remains independently
    // qualified by the existing retirement machinery.
    if (resultingPending &&
        m_coordinator.Correlate(resultingPending->transitionGeneration) ==
            requested.correlation &&
        (resultingPending->state == PendingOutputState::REQUESTED ||
         resultingPending->state == PendingOutputState::READY) &&
        !resultingPending->destructiveActivation &&
        !m_coordinator.HasPreparedActivation())
    {
      MarkCorrelationBindingsRetiring(*requested.correlation);
      m_coordinator.CancelPendingForReplacement();

      if (m_cancelledRuntimeCandidate &&
          m_cancelledRuntimeCandidate->correlation == *requested.correlation)
        m_cancelledRuntimeCandidate.reset();

      m_requiresRequalification = true;

      CLog::Log(LOGINFO,
                "RUNTIME-OUTPUT-CANDIDATE state=REJECTED_ADMISSION_SETTLED "
                "owner={} correlation={}:{}",
                scope.runtimeCandidateOwner.value,
                requested.correlation->coordinatorLifetimeIdentity.value,
                requested.correlation->transitionGeneration);
    }

    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::COORDINATOR_REJECTED;
    observation.shouldLog = true;
    return observation;
  }
  observation.shouldLog = true;
  return observation;
}

VideoOutputShadowObservation VideoOutputTransitionService::AdmitRuntimeOutputCandidate(
    CurrentOutputAuthorizationCommand command)
{
  std::lock_guard lock(m_mutex);
  VideoOutputShadowObservation rejected;
  rejected.classification = VideoOutputShadowClassification::REJECTED;
  rejected.reason = VideoOutputShadowReason::INVALID_COMMAND_TRANSPORT;
  if (command.authorization.owner != OutputAuthorizationOwner::RUNTIME_OUTPUT_REQUEST ||
      !command.runtimeOutputCandidateScope || !command.runtimeOutputContracts ||
      m_mailbox.ActivationDeferred())
    return rejected;

  const auto publication = m_mailbox.Publish(std::move(command));
  if (publication != CurrentOutputMailboxResult::PUBLISHED)
    return rejected;
  const auto event = m_mailbox.Peek();
  if (!event || event->type != CurrentOutputMailboxEventType::COMMAND || !event->command ||
      !m_mailbox.Matches(*event))
    return rejected;

  auto observation = m_observer.Observe(*event, m_mailbox.QualificationGeneration());
  if (!m_mailbox.Consume(*event))
  {
    observation.classification = VideoOutputShadowClassification::REJECTED;
    observation.reason = VideoOutputShadowReason::STALE_MAILBOX_GENERATION;
    observation.shouldLog = true;
  }
  return observation;
}

OutputOwnerBindingStatus VideoOutputTransitionService::RegisterRuntimeOutputOwnersCandidate(
    OutputTransitionCorrelation correlation,
    OutputOwnerInstanceIdentity ownerIdentity,
    std::optional<GuiCompositeResourceIdentity> directGuiOwner)
{
  std::lock_guard lock(m_mutex);
  return m_observer.RegisterRuntimeOutputOwnersCandidate(correlation, ownerIdentity,
                                                        std::move(directGuiOwner));
}

OutputOwnerBindingStatus VideoOutputTransitionService::CancelRuntimeOutputOwnersCandidate(
    OutputTransitionCorrelation correlation,
    OutputOwnerInstanceIdentity ownerIdentity) noexcept
{
  std::lock_guard lock(m_mutex);
  return m_observer.CancelRuntimeOutputOwnersCandidate(correlation, ownerIdentity);
}

OutputOwnerBindingStatus VideoOutputTransitionService::CancelAbandonedGuiCandidateBinding(
    OutputTransitionCorrelation correlation,
    OutputOwnerInstanceIdentity owner,
    GuiCompositeResourceIdentity resource,
    OutputResourceToken token) noexcept
{
  std::lock_guard lock(m_mutex);
  return m_observer.CancelAbandonedGuiCandidateBinding(correlation, owner, resource, token);
}

OutputActivationDeferralResult VideoOutputTransitionService::BeginActivationDeferral(
    OutputTransitionCorrelation correlation)
{
  std::lock_guard lock(m_mutex);
  const auto& coordinator = m_observer.Coordinator();
  const auto& pending = coordinator.GetPending();
  const auto pendingCorrelation =
      pending ? coordinator.Correlate(pending->transitionGeneration) : std::nullopt;
  const bool pendingStateEligible = pending &&
      (pending->state == PendingOutputState::READY ||
       pending->state == PendingOutputState::PREVIOUS_SURFACE_DESTROYED);
  if (!correlation.IsValid() || !pending || pendingCorrelation != correlation)
    return OutputActivationDeferralResult::STALE_CORRELATION;
  if (!pendingStateEligible)
    return OutputActivationDeferralResult::WAITING_FOR_PENDING_READY;

  if (m_mailbox.BeginActivationDeferral(correlation) ||
      m_mailbox.ActivationDeferral() == correlation)
    return OutputActivationDeferralResult::BEGUN;
  return OutputActivationDeferralResult::WAITING_FOR_PENDING_READY;
}

bool VideoOutputTransitionService::EndActivationDeferral(
    OutputTransitionCorrelation correlation) noexcept
{
  std::lock_guard lock(m_mutex);
  return m_mailbox.EndActivationDeferral(correlation);
}

OutputCoordinatorResult VideoOutputTransitionService::PreparePhysicalActivationPlan(
    OutputTransitionCorrelation correlation,
    PhysicalActivationPlan& plan,
    PhysicalActivationPlanContext context)
{
  std::lock_guard lock(m_mutex);
  if (m_mailbox.ActivationDeferral() != correlation)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            correlation.transitionGeneration};
  return m_observer.PreparePhysicalActivationPlan(correlation, plan, std::move(context));
}

OutputCoordinatorResult VideoOutputTransitionService::BeginDestructiveActivation(
    OutputTransitionCorrelation correlation)
{
  std::lock_guard lock(m_mutex);
  if (m_mailbox.ActivationDeferral() != correlation)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            correlation.transitionGeneration};
  return m_observer.BeginCoordinatorDestructiveActivation(correlation);
}

OutputCoordinatorResult VideoOutputTransitionService::BeginDestructiveActivation(
    const PhysicalActivationPlan& plan)
{
  std::lock_guard lock(m_mutex);
  if (m_mailbox.ActivationDeferral() != plan.correlation)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            plan.correlation.transitionGeneration};
  return m_observer.BeginCoordinatorDestructiveActivation(plan);
}

bool VideoOutputTransitionService::AbortDestructiveActivationBeforeDisposition(
    OutputTransitionCorrelation correlation,
    uint64_t activationAttemptGeneration) noexcept
{
  std::lock_guard lock(m_mutex);
  return m_mailbox.ActivationDeferral() == correlation &&
         m_observer.AbortCoordinatorDestructiveActivationBeforeDisposition(
             correlation, activationAttemptGeneration);
}

bool VideoOutputTransitionService::RequiresDestructiveActivation(
    OutputTransitionCorrelation correlation) const
{
  std::lock_guard lock(m_mutex);
  return m_mailbox.ActivationDeferral() == correlation &&
         m_observer.RequiresCoordinatorDestructiveSurfaceActivation(correlation);
}

std::optional<uint64_t> VideoOutputTransitionService::DestructiveActivationAttempt(
    OutputTransitionCorrelation correlation) const
{
  std::lock_guard lock(m_mutex);
  if (m_mailbox.ActivationDeferral() != correlation)
    return std::nullopt;
  return m_observer.CoordinatorDestructiveActivationAttempt(correlation);
}

bool VideoOutputTransitionService::PreviousSurfaceDestroyed(
    OutputTransitionCorrelation correlation) const
{
  std::lock_guard lock(m_mutex);
  return m_mailbox.ActivationDeferral() == correlation &&
         m_observer.CoordinatorPreviousSurfaceDestroyed(correlation);
}

OutputCoordinatorResult VideoOutputTransitionService::RecordPreviousSurfaceDisposition(
    OutputTransitionCorrelation correlation,
    uint64_t activationAttemptGeneration,
    PreviousSurfaceDisposition disposition)
{
  std::lock_guard lock(m_mutex);
  if (m_mailbox.ActivationDeferral() != correlation)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            correlation.transitionGeneration};
  return m_observer.RecordCoordinatorSurfaceDisposition(
      correlation, activationAttemptGeneration, disposition);
}

OutputCoordinatorResult VideoOutputTransitionService::RecordPreviousSurfaceDisposition(
    const PhysicalActivationPlan& plan,
    uint64_t activationAttemptGeneration,
    PreviousSurfaceDisposition disposition)
{
  std::lock_guard lock(m_mutex);
  if (m_mailbox.ActivationDeferral() != plan.correlation)
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES,
            plan.correlation.transitionGeneration};
  return m_observer.RecordCoordinatorSurfaceDisposition(
      plan, activationAttemptGeneration, disposition);
}

std::optional<OutputResourceToken> VideoOutputTransitionService::PreparedSurfaceOwnerToken(
    OutputTransitionCorrelation correlation) const
{
  std::lock_guard lock(m_mutex);
  return m_observer.PreparedSurfaceOwnerToken(correlation);
}

OutputOwnerBindingStatus VideoOutputTransitionService::PrepareOutputActivation(
    OutputTransitionCorrelation correlation,
    std::optional<OutputResourceToken> surfaceToken,
    std::optional<uint64_t> activationAttemptGeneration,
    OutputCoordinatorActivationReservation& reservation)
{
  reservation = {};
  std::lock_guard lock(m_mutex);
  if (m_mailbox.ActivationDeferral() != correlation)
    return OutputOwnerBindingStatus::STALE_TRANSITION;

  OutputCoordinatorActivationTicket coordinatorTicket;
  const auto result = m_observer.PrepareCoordinatorActivation(
      correlation, surfaceToken, activationAttemptGeneration, coordinatorTicket);
  if (result.code != OutputCoordinatorResultCode::ACTIVATION_PREPARED)
    return result.code == OutputCoordinatorResultCode::INVALID_PREREQUISITES
               ? OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE
               : OutputOwnerBindingStatus::INVALID;

  OutputOwnerBindingPromotionTicket ownerBindings;
  const auto status = m_observer.PrepareOwnerBindingPromotion(
      correlation, coordinatorTicket, ownerBindings);
  if (status != OutputOwnerBindingStatus::BOUND)
  {
    m_observer.CancelCoordinatorActivation(coordinatorTicket);
    return status;
  }
  reservation = {correlation, coordinatorTicket, std::move(ownerBindings), {}};
  return OutputOwnerBindingStatus::BOUND;
}

OutputOwnerBindingStatus VideoOutputTransitionService::PrepareOutputActivation(
    const PhysicalActivationPlan& plan,
    std::optional<OutputResourceToken> surfaceToken,
    std::optional<uint64_t> activationAttemptGeneration,
    OutputCoordinatorActivationReservation& reservation,
    OutputActivationReservationPreparationDiagnostics* diagnostics,
    std::optional<uint64_t> successorSurfaceResourceGeneration)
{
  reservation = {};
  if (diagnostics)
    *diagnostics = {};
  std::lock_guard lock(m_mutex);
  if (m_mailbox.ActivationDeferral() != plan.correlation)
  {
    if (diagnostics)
    {
      diagnostics->stage = OutputActivationReservationPreparationStage::MAILBOX_CORRELATION;
      diagnostics->coordinatorResult = OutputCoordinatorResultCode::STALE_TRANSITION;
    }
    return OutputOwnerBindingStatus::STALE_TRANSITION;
  }

  OutputCoordinatorActivationTicket coordinatorTicket;
  const auto result = m_observer.PrepareCoordinatorActivation(
      plan, surfaceToken, activationAttemptGeneration, coordinatorTicket);
  if (diagnostics)
  {
    diagnostics->stage = OutputActivationReservationPreparationStage::COORDINATOR_PREPARATION;
    diagnostics->coordinatorResult = result.code;
    diagnostics->coordinatorPhysicalActivationPlanGeneration =
        coordinatorTicket.physicalActivationPlanGeneration;
  }
  if (result.code != OutputCoordinatorResultCode::ACTIVATION_PREPARED)
    return result.code == OutputCoordinatorResultCode::INVALID_PREREQUISITES
               ? OutputOwnerBindingStatus::WAITING_FOR_OTHER_RESOURCE
               : OutputOwnerBindingStatus::INVALID;

  OutputOwnerBindingPromotionTicket ownerBindings;
  OutputOwnerBindingPromotionDiagnostics ownerBindingDiagnostics;
  const auto status = m_observer.PrepareOwnerBindingPromotion(
      plan.correlation, coordinatorTicket, ownerBindings, &ownerBindingDiagnostics,
      successorSurfaceResourceGeneration);
  if (diagnostics)
  {
    diagnostics->stage = OutputActivationReservationPreparationStage::OWNER_BINDING_PROMOTION;
    diagnostics->ownerBindingStatus = status;
    diagnostics->ownerBinding = ownerBindingDiagnostics;
    diagnostics->coordinatorPhysicalActivationPlanGeneration =
        coordinatorTicket.physicalActivationPlanGeneration;
  }
  if (status != OutputOwnerBindingStatus::BOUND)
  {
    m_observer.CancelCoordinatorActivation(coordinatorTicket);
    return status;
  }
  reservation = {plan.correlation, coordinatorTicket, std::move(ownerBindings), plan};
  if (diagnostics)
  {
    diagnostics->stage = OutputActivationReservationPreparationStage::BOUND;
    diagnostics->ownerBindingStatus = status;
  }
  return OutputOwnerBindingStatus::BOUND;
}

bool VideoOutputTransitionService::IsOutputActivationCurrent(
    const OutputCoordinatorActivationReservation& reservation) const
{
  std::lock_guard lock(m_mutex);
  return reservation.IsValid() &&
         m_mailbox.ActivationDeferral() == reservation.correlation &&
         m_observer.IsCoordinatorActivationCurrent(reservation.coordinator) &&
         m_observer.IsOwnerBindingPromotionCurrent(reservation.ownerBindings);
}

OutputActivationCommitGateResult VideoOutputTransitionService::CommitOutputActivation(
    const OutputCoordinatorActivationReservation& reservation,
    OutputActivationCommitFunction commitHostAndRuntime,
    void* commitContext) noexcept
{
  std::unique_lock lock(m_mutex, std::try_to_lock);
  if (!lock.owns_lock())
    return OutputActivationCommitGateResult::BUSY;
  if (!reservation.IsValid() || !commitHostAndRuntime ||
      m_mailbox.ActivationDeferral() != reservation.correlation ||
      !m_observer.IsCoordinatorActivationCurrent(reservation.coordinator) ||
      !m_observer.IsOwnerBindingPromotionCurrent(reservation.ownerBindings))
    return OutputActivationCommitGateResult::STALE;
  if (!commitHostAndRuntime(commitContext))
    return OutputActivationCommitGateResult::STALE;
  m_observer.CommitCoordinatorActivationAfterValidation();
  m_observer.CommitOwnerBindingPromotionAfterValidation(reservation.ownerBindings);
  return OutputActivationCommitGateResult::COMMITTED;
}

OutputActivationCommitGateResult VideoOutputTransitionService::PublishOutputExecution(
    const OutputCoordinatorActivationReservation& reservation,
    OutputActivationCommitFunction publishExecution,
    void* publishContext) noexcept
{
  std::unique_lock lock(m_mutex, std::try_to_lock);
  if (!lock.owns_lock())
    return OutputActivationCommitGateResult::BUSY;
  if (!reservation.IsValid() || !publishExecution ||
      m_mailbox.ActivationDeferral() != reservation.correlation ||
      !m_observer.IsCoordinatorActivationCurrent(reservation.coordinator) ||
      !m_observer.IsOwnerBindingPromotionCurrent(reservation.ownerBindings))
    return OutputActivationCommitGateResult::STALE;
  return publishExecution(publishContext) ? OutputActivationCommitGateResult::COMMITTED
                                            : OutputActivationCommitGateResult::STALE;
}

std::optional<OutputActivationAbandonmentTicket>
VideoOutputTransitionService::PrepareOutputActivationAbandonment(
    const OutputCoordinatorActivationReservation& reservation,
    OutputOwnerInstanceIdentity candidateRuntimeOwner) noexcept
{
  std::lock_guard lock(m_mutex);
  if (!reservation.IsValid() || !candidateRuntimeOwner.IsValid() ||
      m_mailbox.ActivationDeferral() != reservation.correlation ||
      !m_observer.IsCoordinatorActivationCurrent(reservation.coordinator) ||
      !m_observer.IsOwnerBindingPromotionCurrent(reservation.ownerBindings))
    return std::nullopt;

  auto coordinator = m_observer.Coordinator().PrepareActivationAbandonment(
      reservation.coordinator, reservation.correlation);
  if (!coordinator)
    return std::nullopt;

  OutputActivationAbandonmentTicket ticket;
  ticket.correlation = reservation.correlation;
  ticket.coordinator = std::move(*coordinator);
  ticket.ownerBindings = reservation.ownerBindings;
  ticket.candidateRuntimeOwner = candidateRuntimeOwner;
  try
  {
    for (const auto& sealed : ticket.ownerBindings.sealedBindings)
    {
      if (sealed.index >= m_observer.m_ownerBindings.size() ||
          !SameSealedOwnerBinding(m_observer.m_ownerBindings[sealed.index], sealed.binding))
        return std::nullopt;
      if (sealed.binding.correlation != ticket.correlation ||
          sealed.binding.lifecycle != OutputOwnerBindingLifecycle::PREPARED)
        continue;
      if (sealed.binding.kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
          sealed.binding.ownerInstanceIdentity != candidateRuntimeOwner)
        return std::nullopt;
      ticket.terminalizeCandidateBindings.push_back(sealed.index);
    }
  }
  catch (...)
  {
    return std::nullopt;
  }

  if (!ticket.IsValid() ||
      std::none_of(ticket.terminalizeCandidateBindings.begin(),
                   ticket.terminalizeCandidateBindings.end(), [&](size_t index)
                   {
                     return m_observer.m_ownerBindings[index].kind ==
                            OutputResourceKind::RUNTIME_OUTPUT_TARGET;
                   }))
    return std::nullopt;
  return ticket;
}

OutputActivationCommitGateResult VideoOutputTransitionService::CommitOutputActivationAbandonment(
    const OutputActivationAbandonmentTicket& ticket,
    OutputActivationCommitFunction abandonPresentationTarget,
    void* commitContext) noexcept
{
  std::unique_lock lock(m_mutex, std::try_to_lock);
  if (!lock.owns_lock())
    return OutputActivationCommitGateResult::BUSY;
  if (!ticket.IsValid() || !abandonPresentationTarget ||
      m_mailbox.ActivationDeferral() != ticket.correlation ||
      !m_observer.Coordinator().IsActivationAbandonmentCurrent(ticket.coordinator) ||
      !m_observer.IsOwnerBindingPromotionCurrent(ticket.ownerBindings))
    return OutputActivationCommitGateResult::STALE;
  for (const size_t index : ticket.terminalizeCandidateBindings)
  {
    if (index >= m_observer.m_ownerBindings.size() ||
        m_observer.m_ownerBindings[index].correlation != ticket.correlation ||
        m_observer.m_ownerBindings[index].lifecycle != OutputOwnerBindingLifecycle::PREPARED ||
        (m_observer.m_ownerBindings[index].kind == OutputResourceKind::RUNTIME_OUTPUT_TARGET &&
         m_observer.m_ownerBindings[index].ownerInstanceIdentity !=
             ticket.candidateRuntimeOwner))
      return OutputActivationCommitGateResult::STALE;
  }
  if (!abandonPresentationTarget(commitContext))
    return OutputActivationCommitGateResult::STALE;

  // The PTA callback is the single abandonment boundary. All remaining operations are prepared,
  // allocation-free commits protected by this service lock.
  m_observer.Coordinator().CommitActivationAbandonmentAfterValidation(ticket.coordinator);
  m_observer.CommitOwnerBindingAbandonmentAfterValidation(ticket);
  m_mailbox.EndActivationDeferralAfterValidation(ticket.correlation);
  return OutputActivationCommitGateResult::COMMITTED;
}

void VideoOutputTransitionService::CancelOutputActivationReservation(
    OutputTransitionCorrelation correlation,
    const OutputCoordinatorActivationReservation& reservation) noexcept
{
  std::lock_guard lock(m_mutex);
  if (!correlation.IsValid() || m_mailbox.ActivationDeferral() != correlation)
    return;
  if (reservation.IsValid())
    m_observer.CancelCoordinatorActivation(reservation.coordinator);
}

OutputCoordinatorResult VideoOutputTransitionService::AdoptExistingPhysicalBaseline(
    const OutputExistingPhysicalBaselineFacts& facts,
    const VideoOutputContracts& contracts)
{
  std::lock_guard lock(m_mutex);
  return m_observer.AdoptExistingPhysicalBaseline(facts, contracts);
}

OutputCoordinatorResult VideoOutputTransitionService::AdoptPresentedGuiSdrReplacement(
    const OutputPresentedGuiSdrPredecessor& predecessor,
    const OutputExistingPhysicalBaselineFacts& successor,
    const VideoOutputContracts& contracts)
{
  std::lock_guard lock(m_mutex);
  return m_observer.AdoptPresentedGuiSdrReplacement(predecessor, successor, contracts);
}

OutputCoordinatorResult VideoOutputTransitionService::AdoptPresentedGuiGeometryReplacement(
    const OutputPresentedGuiGeometryPredecessor& predecessor,
    const OutputExistingPhysicalBaselineFacts& successor,
    const VideoOutputContracts& contracts)
{
  std::lock_guard lock(m_mutex);
  return m_observer.AdoptPresentedGuiGeometryReplacement(predecessor, successor, contracts);
}

OutputCoordinatorResult VideoOutputTransitionService::BeginFinalShutdownRetirement(
    OutputOwnerInstanceIdentity runtimeOwner)
{
  if (!runtimeOwner.IsValid())
    return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};

  std::lock_guard lock(m_mutex);
  auto& coordinator = m_observer.Coordinator();
  const auto& active = coordinator.GetActive();
  if (!active || coordinator.HasPreparedActivation())
    return {OutputCoordinatorResultCode::TRANSITION_IN_PROGRESS};

  const auto ownerIdentity = active->ownerIdentity;
  const auto& resources = active->resources;
  const auto tokenFor = [&](OutputResourceKind kind) -> std::optional<OutputResourceToken>
  {
    switch (kind)
    {
      case OutputResourceKind::SURFACE: return resources.surface;
      case OutputResourceKind::METADATA: return resources.metadata.token;
      case OutputResourceKind::RENDER_TARGET: return resources.target.token;
      case OutputResourceKind::RUNTIME_OUTPUT_TARGET:
        return resources.runtimeOutputTarget ? resources.runtimeOutputTarget->token : std::nullopt;
      case OutputResourceKind::GUI_COMPOSITE: return resources.gui.token;
    }
    return std::nullopt;
  };

  // Validate every coordinator token against exactly one ACTIVE binding from the same runtime.
  // A token from another owner, a transferred resource, or a prepared successor cannot be
  // promoted to retirement by this final-shutdown operation.
  const auto bindings = m_observer.OwnerBindingsFor(ownerIdentity);
  constexpr OutputResourceKind kinds[]{OutputResourceKind::SURFACE, OutputResourceKind::METADATA,
                                       OutputResourceKind::RENDER_TARGET,
                                       OutputResourceKind::RUNTIME_OUTPUT_TARGET,
                                       OutputResourceKind::GUI_COMPOSITE};
  for (const auto kind : kinds)
  {
    const auto token = tokenFor(kind);
    if (!token)
      continue;
    const auto matches = std::count_if(bindings.begin(), bindings.end(), [&](const auto& binding)
    {
      return binding.kind == kind && binding.currentOwner == ownerIdentity &&
             binding.ownerInstanceIdentity == runtimeOwner &&
             binding.requirement.HasToken() && binding.requirement.token == token &&
             binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE;
    });
    if (matches != 1)
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  }
  for (const auto& binding : bindings)
  {
    if (binding.lifecycle != OutputOwnerBindingLifecycle::ACTIVE)
      continue;
    if (!binding.requirement.HasToken() || binding.requirement.token != tokenFor(binding.kind) ||
        binding.ownerInstanceIdentity != runtimeOwner)
      return {OutputCoordinatorResultCode::INVALID_PREREQUISITES};
  }

  const auto begun = coordinator.BeginFinalShutdownRetirement(ownerIdentity);
  if (begun.code != OutputCoordinatorResultCode::RETIREMENT_UPDATED)
    return begun;

  bool changed = false;
  for (auto& binding : m_observer.m_ownerBindings)
  {
    if (binding.currentOwner == ownerIdentity &&
        binding.lifecycle == OutputOwnerBindingLifecycle::ACTIVE)
    {
      binding.lifecycle = OutputOwnerBindingLifecycle::RETIRING;
      changed = true;
    }
  }
  if (changed)
    m_observer.BumpOwnerBindingRevision();
  return begun;
}

void VideoOutputTransitionService::RecordPresentationTargetRealization(
    const PresentationTargetRealizationParticipantIdentity& participant)
{
  if (!participant.IsStructurallyValid())
    return;
  std::lock_guard lock(m_mutex);
  auto record = std::find_if(m_videoRetirementRecords.begin(), m_videoRetirementRecords.end(),
                             [&participant](const auto& candidate)
  {
    return candidate.generation == participant.targetGeneration &&
           candidate.identity == participant.targetIdentity;
  });
  if (record == m_videoRetirementRecords.end())
  {
    m_videoRetirementRecords.push_back(
        {participant.targetGeneration, participant.targetIdentity, false, {participant}, {}});
    return;
  }
  const auto duplicate = std::find(record->realizations.begin(), record->realizations.end(),
                                   participant);
  if (duplicate == record->realizations.end())
  {
    record->realizations.push_back(participant);
    // A new exact renderer execution may begin using a still-active physical target after a
    // prior RenderManager detached. Its old drain snapshot cannot qualify this later use.
    record->frameReferencesComplete = false;
  }
}

void VideoOutputTransitionService::RecordPresentationTargetRealizationTerminality(
    const PresentationTargetRealizationParticipantIdentity& participant)
{
  if (!participant.IsStructurallyValid())
    return;
  std::lock_guard lock(m_mutex);
  auto record = std::find_if(m_videoRetirementRecords.begin(), m_videoRetirementRecords.end(),
                             [&participant](const auto& candidate)
  {
    return candidate.generation == participant.targetGeneration &&
           candidate.identity == participant.targetIdentity;
  });
  if (record == m_videoRetirementRecords.end() ||
      std::find(record->realizations.begin(), record->realizations.end(), participant) ==
          record->realizations.end())
    return;
  if (std::find(record->terminalities.begin(), record->terminalities.end(), participant) ==
      record->terminalities.end())
    record->terminalities.push_back(participant);
}

void VideoOutputTransitionService::RecordPresentationTargetFrameReferencesComplete(
    const PresentationTargetGeneration& generation,
    const PresentationTargetIdentity& identity)
{
  if (!generation.IsValid() || !identity.IsValid())
    return;
  std::lock_guard lock(m_mutex);
  auto record = std::find_if(m_videoRetirementRecords.begin(), m_videoRetirementRecords.end(),
                             [&generation, &identity](const auto& candidate)
  {
    return candidate.generation == generation && candidate.identity == identity;
  });
  if (record == m_videoRetirementRecords.end())
    m_videoRetirementRecords.push_back({generation, identity, true, {}, {}});
  else
    record->frameReferencesComplete = true;
}

VideoOutputTransitionService::PresentationTargetVideoRetirementFacts
VideoOutputTransitionService::ObservePresentationTargetVideoRetirement(
    const PresentationTargetGeneration& generation,
    const PresentationTargetIdentity& identity) const
{
  PresentationTargetVideoRetirementFacts result;
  result.generation = generation;
  result.identity = identity;
  if (!generation.IsValid() || !identity.IsValid())
    return result;
  std::lock_guard lock(m_mutex);
  const auto record = std::find_if(m_videoRetirementRecords.begin(), m_videoRetirementRecords.end(),
                                  [&generation, &identity](const auto& candidate)
  {
    return candidate.generation == generation && candidate.identity == identity;
  });
  if (record == m_videoRetirementRecords.end())
    return result;
  if (record->frameReferencesComplete)
    result.frameReferences = PresentationTargetRetirementEvidenceState::COMPLETE;
  result.realizations = record->realizations;
  result.terminalities = record->terminalities;
  return result;
}

void VideoOutputTransitionService::ForgetPresentationTargetVideoRetirement(
    const PresentationTargetGeneration& generation,
    const PresentationTargetIdentity& identity)
{
  std::lock_guard lock(m_mutex);
  std::erase_if(m_videoRetirementRecords, [&generation, &identity](const auto& candidate)
  {
    return candidate.generation == generation && candidate.identity == identity;
  });
}

std::vector<OutputOwnerResourceBinding> VideoOutputTransitionService::OwnerBindingsFor(
    OutputActiveOwnerIdentity ownerIdentity) const
{
  std::lock_guard lock(m_mutex);
  return m_observer.OwnerBindingsFor(ownerIdentity);
}

std::vector<OutputOwnerResourceBinding> VideoOutputTransitionService::OwnerBindingsForRuntimeOwner(
    OutputOwnerInstanceIdentity ownerIdentity) const
{
  if (!ownerIdentity.IsValid())
    return {};
  std::lock_guard lock(m_mutex);
  const auto bindings = m_observer.OwnerBindings();
  std::vector<OutputOwnerResourceBinding> result;
  std::copy_if(bindings.begin(), bindings.end(), std::back_inserter(result),
               [&ownerIdentity](const auto& binding)
  {
    return binding.ownerInstanceIdentity == ownerIdentity;
  });
  return result;
}

std::vector<OutputOwnerResourceBinding> VideoOutputTransitionService::OwnerBindingsFor(
    OutputTransitionCorrelation correlation) const
{
  std::lock_guard lock(m_mutex);
  return m_observer.OwnerBindingsFor(correlation);
}

PresentationTargetRetirementEvidenceState
VideoOutputTransitionService::ObservePresentationTargetOutputRetirement(
    const PresentationTargetUseCorrelation& target) const
{
  std::lock_guard lock(m_mutex);
  return m_observer.Coordinator().ObservePresentationTargetOutputRetirement(target);
}

OutputOwnerRetirementResult VideoOutputTransitionService::CompleteOwnerResourceRetirement(
    OutputActiveOwnerIdentity ownerIdentity,
    OutputResourceKind kind,
    OutputResourceToken token,
    OutputResourceCompletion completion)
{
  if (!ownerIdentity.IsValid() || !token.IsValid())
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  std::lock_guard lock(m_mutex);
  const auto bindings = m_observer.OwnerBindingsFor(ownerIdentity);
  const auto exact = std::count_if(bindings.begin(), bindings.end(), [kind, token](const auto& binding)
  {
    return binding.kind == kind && binding.requirement.HasToken() &&
           binding.requirement.token == token &&
           binding.lifecycle == OutputOwnerBindingLifecycle::RETIRING;
  });
  if (exact != 1)
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  return m_observer.CompleteOwnerResourceRetirement(ownerIdentity, kind, token, completion);
}

OutputOwnerRetirementResult VideoOutputTransitionService::CompleteOwnerResourceRetirement(
    OutputTransitionCorrelation correlation,
    OutputResourceKind kind,
    OutputResourceToken token,
    OutputResourceCompletion completion)
{
  if (!correlation.IsValid() || !token.IsValid())
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION}};
  std::lock_guard lock(m_mutex);
  const auto bindings = m_observer.OwnerBindingsFor(correlation);
  const auto exact = std::count_if(bindings.begin(), bindings.end(), [kind, token](const auto& binding)
  {
    return binding.kind == kind && binding.requirement.HasToken() &&
           binding.requirement.token == token;
  });
  if (exact != 1)
    return {OutputOwnerRetirementStatus::STALE,
            {OutputCoordinatorResultCode::STALE_RESOURCE_COMPLETION,
             correlation.transitionGeneration}};
  return m_observer.CompleteOwnerResourceRetirement(
      correlation.transitionGeneration, kind, token, completion);
}

} // namespace KODI::VIDEO
