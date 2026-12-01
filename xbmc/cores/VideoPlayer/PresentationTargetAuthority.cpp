/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PresentationTargetAuthority.h"
#include "utils/FlightOwnerCausality.h"

#include <limits>

namespace KODI::VIDEO
{

PresentationTargetCoordinatorSnapshot PresentationTargetAuthority::Snapshot() const
{
  if (!KODI::UTILS::CAUSAL::Enabled())
  {
    std::scoped_lock lock(m_mutex);
    return m_coordinator.Snapshot();
  }
  const auto start = KODI::UTILS::FlightRecorderMonotonicNowNs();
  std::unique_lock lock(m_mutex);
  const auto acquired = KODI::UTILS::FlightRecorderMonotonicNowNs();
  const auto snapshot = m_coordinator.Snapshot();
  const auto sampled = KODI::UTILS::FlightRecorderMonotonicNowNs();
  lock.unlock();
  KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::AUTHORITY_LOCK, KODI::UTILS::FlightEvent::COMPLETE,
      0, {KODI::UTILS::CurrentFlightApplicationIteration(), 0, start, acquired, sampled,
          snapshot.active ? snapshot.active->generation.value : 0,
          snapshot.preparing ? snapshot.preparing->generation.value : 0});
  return snapshot;
}

std::optional<PresentationTargetGeneration> PresentationTargetAuthority::BeginPreparing(
    const PresentationTargetIdentity& identity)
{
  std::scoped_lock lock(m_mutex);
  if (m_activationTicket)
    return std::nullopt;
  return m_coordinator.BeginPreparing(identity);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::ReconcileCandidate(
    const PresentationTargetCandidateObservation& candidate)
{
  std::scoped_lock lock(m_mutex);
  if (m_activationTicket)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
  return m_coordinator.ReconcileCandidate(candidate);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::PublishSemanticTarget(
    const PresentationTargetIdentity& identity)
{
  if (!identity.IsValid())
    return PresentationTargetCoordinatorResult::INVALID_IDENTITY;

  std::scoped_lock lock(m_mutex);
  if (m_activationTicket)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
  const auto before = m_coordinator.Snapshot();
  const auto result = m_coordinator.ReconcileCandidate(
      {PresentationTargetCandidateAvailability::AVAILABLE, identity});
  if (result != PresentationTargetCoordinatorResult::ACCEPTED)
    return result;
  const auto after = m_coordinator.Snapshot();
  if (after.active && after.active->identity == identity)
    return PresentationTargetCoordinatorResult::ACCEPTED;
  if (!after.preparing || after.preparing->identity != identity)
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  // This compatibility path is retained for backends whose legacy platform target is already
  // physically realized when published. Native Vulkan overrides the publication hook and only
  // reconciles PREPARING; it must obtain a conductor activation ticket after real WSI readiness.
  const PresentationTargetActivationEvidence evidence{
      after.preparing->generation, identity, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  return m_coordinator.ActivateSuccessor(
      evidence, before.active ? std::optional{before.active->generation} : std::nullopt);
}

std::optional<PresentationTargetActivationTicket> PresentationTargetAuthority::PrepareActivation(
    const PresentationTargetActivationEvidence& evidence,
    std::optional<PresentationTargetGeneration> expectedActive)
{
  std::scoped_lock lock(m_mutex);
  if (!evidence.generation.IsValid() || !evidence.identity.IsValid() ||
      evidence.candidateCurrent != PresentationTargetReadiness::READY ||
      evidence.output != PresentationTargetReadiness::READY ||
      evidence.realization != PresentationTargetReadiness::READY)
    return std::nullopt;

  const auto snapshot = m_coordinator.Snapshot();
  const bool successorMatches =
      snapshot.preparing && snapshot.preparing->generation == evidence.generation &&
      snapshot.preparing->identity == evidence.identity &&
      ((expectedActive && snapshot.active && snapshot.active->generation == *expectedActive) ||
       (!expectedActive && !snapshot.active));
  const bool activeReaffirmed =
      snapshot.active && snapshot.active->generation == evidence.generation &&
      snapshot.active->identity == evidence.identity && expectedActive == evidence.generation &&
      !snapshot.preparing;
  if ((!successorMatches && !activeReaffirmed) ||
      (snapshot.active && snapshot.retiring && !activeReaffirmed))
    return std::nullopt;

  if (m_activationTicket)
  {
    if (m_activationTicket->generation == evidence.generation &&
        m_activationTicket->identity == evidence.identity &&
        m_activationTicket->expectedActive == expectedActive)
      return m_activationTicket;
    return std::nullopt;
  }
  if (m_activationTicketSerial == std::numeric_limits<std::uint64_t>::max())
    return std::nullopt;

  m_activationTicket = PresentationTargetActivationTicket{
      evidence.generation, evidence.identity, expectedActive, ++m_activationTicketSerial,
      activeReaffirmed};
  return m_activationTicket;
}

bool PresentationTargetAuthority::IsActivationTicketCurrent(
    const PresentationTargetActivationTicket& ticket) const
{
  std::scoped_lock lock(m_mutex);
  if (!ticket.IsValid() || !m_activationTicket || *m_activationTicket != ticket)
    return false;
  const auto snapshot = m_coordinator.Snapshot();
  const bool targetCurrent =
      ticket.reaffirmsActive
          ? (snapshot.active && snapshot.active->generation == ticket.generation &&
             snapshot.active->identity == ticket.identity && !snapshot.preparing)
          : (snapshot.preparing && snapshot.preparing->generation == ticket.generation &&
             snapshot.preparing->identity == ticket.identity);
  return targetCurrent &&
          ((ticket.expectedActive && snapshot.active &&
           snapshot.active->generation == *ticket.expectedActive) ||
          (!ticket.expectedActive && !snapshot.active)) &&
         (ticket.reaffirmsActive || !snapshot.active || !snapshot.retiring);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::CommitActivation(
    const PresentationTargetActivationTicket& ticket)
{
  std::scoped_lock lock(m_mutex);
  if (!ticket.IsValid() || !m_activationTicket || *m_activationTicket != ticket)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  const auto snapshot = m_coordinator.Snapshot();
  const bool targetCurrent =
      ticket.reaffirmsActive
          ? (snapshot.active && snapshot.active->generation == ticket.generation &&
             snapshot.active->identity == ticket.identity && !snapshot.preparing)
          : (snapshot.preparing && snapshot.preparing->generation == ticket.generation &&
             snapshot.preparing->identity == ticket.identity);
  if (!targetCurrent ||
      (ticket.expectedActive && (!snapshot.active ||
                                 snapshot.active->generation != *ticket.expectedActive)) ||
      (!ticket.expectedActive && snapshot.active) ||
      (snapshot.active && snapshot.retiring && !ticket.reaffirmsActive))
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  if (ticket.reaffirmsActive)
  {
    m_activationTicket.reset();
    return PresentationTargetCoordinatorResult::ACCEPTED;
  }

  const PresentationTargetActivationEvidence evidence{
      ticket.generation, ticket.identity, PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY, PresentationTargetReadiness::READY};
  const auto result = m_coordinator.ActivateSuccessor(evidence, ticket.expectedActive);
  if (result == PresentationTargetCoordinatorResult::ACCEPTED)
    m_activationTicket.reset();
  return result;
}

bool PresentationTargetAuthority::CancelActivation(
    const PresentationTargetActivationTicket& ticket)
{
  std::scoped_lock lock(m_mutex);
  if (!ticket.IsValid() || !m_activationTicket || *m_activationTicket != ticket)
    return false;
  m_activationTicket.reset();
  return true;
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::AbandonActivation(
    const PresentationTargetActivationTicket& ticket)
{
  std::scoped_lock lock(m_mutex);
  if (!ticket.IsValid() || !m_activationTicket || *m_activationTicket != ticket)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  const auto snapshot = m_coordinator.Snapshot();
  if (ticket.reaffirmsActive || !snapshot.preparing ||
      snapshot.preparing->generation != ticket.generation ||
      snapshot.preparing->identity != ticket.identity ||
      snapshot.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
      snapshot.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED ||
      (ticket.expectedActive &&
       (!snapshot.active || snapshot.active->generation != *ticket.expectedActive ||
        snapshot.active->useAdmission != PresentationTargetUseAdmission::CLOSED)) ||
      (!ticket.expectedActive && snapshot.active) ||
      (snapshot.active && snapshot.retiring))
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  // Both mutations are protected by the authority mutex. No reader can observe an abandoned
  // activation ticket while its exact PREPARING role remains promotable.
  const auto result = m_coordinator.MarkTerminal(ticket.generation);
  if (result == PresentationTargetCoordinatorResult::ACCEPTED)
    m_activationTicket.reset();
  return result;
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::SupersedeUnpresentedActivation(
    const PresentationTargetActivationTicket& ticket,
    const PresentationTargetIdentity& successorIdentity)
{
  std::scoped_lock lock(m_mutex);
  if (!ticket.IsValid() || !successorIdentity.IsValid() || ticket.reaffirmsActive ||
      !m_activationTicket || *m_activationTicket != ticket || ticket.expectedActive)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  const auto snapshot = m_coordinator.Snapshot();
  if (!snapshot.preparing || snapshot.preparing->generation != ticket.generation ||
      snapshot.preparing->identity != ticket.identity ||
      snapshot.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
      snapshot.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED ||
      snapshot.active || snapshot.retiring)
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  const auto result = m_coordinator.SupersedePreparingCandidate(
      ticket.generation, ticket.identity, successorIdentity);
  if (result == PresentationTargetCoordinatorResult::ACCEPTED)
    m_activationTicket.reset();
  return result;
}

PresentationTargetCoordinatorResult
PresentationTargetAuthority::SupersedeUnpresentedGeometryReplacementActivation(
    const PresentationTargetActivationTicket& ticket,
    const PresentationTargetIdentity& successorIdentity)
{
  std::scoped_lock lock(m_mutex);
  if (!ticket.IsValid() || !successorIdentity.IsValid() || ticket.reaffirmsActive ||
      !ticket.expectedActive || successorIdentity.drawable == ticket.identity.drawable)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  const auto snapshot = m_coordinator.Snapshot();
  if (!m_activationTicket || *m_activationTicket != ticket)
  {
    // Replaying the completed mutation is not activation authorization. Only the exact
    // retired ticket and unchanged PREPARING successor may borrow its completion proof.
    const auto& receipt = m_geometrySupersessionReceipt;
    if (!m_activationTicket && receipt && receipt->retiredTicket == ticket &&
        m_activationTicketSerial == ticket.serial &&
        receipt->successorIdentity == successorIdentity && snapshot.active &&
        snapshot.active->generation == *ticket.expectedActive &&
        snapshot.active->lifecycle == PresentationTargetLifecycle::ACTIVE &&
        snapshot.active->useAdmission == PresentationTargetUseAdmission::CLOSED &&
        !snapshot.retiring && snapshot.preparing &&
        snapshot.preparing->generation == receipt->successorGeneration &&
        snapshot.preparing->identity == receipt->successorIdentity &&
        snapshot.preparing->lifecycle == PresentationTargetLifecycle::PREPARING &&
        snapshot.preparing->useAdmission == PresentationTargetUseAdmission::CLOSED &&
        snapshot.terminal && snapshot.terminal->generation == ticket.generation &&
        snapshot.terminal->identity == ticket.identity &&
        snapshot.terminal->lifecycle == PresentationTargetLifecycle::TERMINAL)
      return PresentationTargetCoordinatorResult::ACCEPTED;
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  }

  auto expectedSuccessor = ticket.identity;
  expectedSuccessor.drawable = successorIdentity.drawable;
  if (expectedSuccessor != successorIdentity)
    return PresentationTargetCoordinatorResult::IDENTITY_MISMATCH;

  if (!snapshot.active || snapshot.active->generation != *ticket.expectedActive ||
      snapshot.active->lifecycle != PresentationTargetLifecycle::ACTIVE ||
      snapshot.active->useAdmission != PresentationTargetUseAdmission::CLOSED ||
      !snapshot.preparing || snapshot.preparing->generation != ticket.generation ||
      snapshot.preparing->identity != ticket.identity ||
      snapshot.preparing->lifecycle != PresentationTargetLifecycle::PREPARING ||
      snapshot.preparing->useAdmission != PresentationTargetUseAdmission::CLOSED ||
      snapshot.retiring)
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  const auto result = m_coordinator.SupersedePreparingCandidate(
      ticket.generation, ticket.identity, successorIdentity);
  if (result == PresentationTargetCoordinatorResult::ACCEPTED)
  {
    const auto after = m_coordinator.Snapshot();
    m_geometrySupersessionReceipt = GeometrySupersessionReceipt{
        ticket, after.preparing->generation, successorIdentity};
    m_activationTicket.reset();
  }
  return result;
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::InvalidateActive(
    PresentationTargetGeneration generation)
{
  std::scoped_lock lock(m_mutex);
  if (m_activationTicket)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
  return m_coordinator.InvalidateActive(generation);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::BeginRetirement(
    PresentationTargetGeneration generation)
{
  std::scoped_lock lock(m_mutex);
  if (m_activationTicket)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
  return m_coordinator.BeginRetirement(generation);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::CloseActiveUseAdmission(
    PresentationTargetGeneration generation, const PresentationTargetIdentity& identity)
{
  std::scoped_lock lock(m_mutex);
  if (m_activationTicket)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
  return m_coordinator.CloseActiveUseAdmission(generation, identity);
}

PresentationTargetCoordinatorResult
PresentationTargetAuthority::CloseActiveUseAdmissionForGuiSdrSuccessor(
    const PresentationTargetActivationTicket& ticket,
    const PresentationTargetIdentity& predecessorIdentity)
{
  std::scoped_lock lock(m_mutex);
  // A generic CloseActiveUseAdmission is deliberately forbidden during any activation ticket.
  // Check this exact successor ticket under the same lock as the eventual predecessor mutation.
  if (!ticket.IsValid() || !m_activationTicket || *m_activationTicket != ticket)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (ticket.reaffirmsActive || !ticket.expectedActive || !predecessorIdentity.IsValid())
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  const auto snapshot = m_coordinator.Snapshot();
  if (!snapshot.active || !snapshot.preparing || snapshot.retiring ||
      snapshot.active->generation != *ticket.expectedActive ||
      snapshot.preparing->generation != ticket.generation ||
      snapshot.preparing->identity != ticket.identity)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (snapshot.active->identity != predecessorIdentity)
    return PresentationTargetCoordinatorResult::IDENTITY_MISMATCH;

  // This exceptional closure authorizes a GUI-only SDR successor over either an existing
  // SDR GUI baseline or a physically ACTIVE PQ VIDEO_GUI predecessor. It never accepts a
  // PQ successor, a different drawable/surface, an active reaffirmation, or a candidate that
  // already acquired physical presentation.
  const auto& active = *snapshot.active;
  const auto& preparing = *snapshot.preparing;
  const bool activeSdr =
      active.identity.output.surfaceEncoding == OutputSurfaceEncoding::SDR &&
      active.identity.output.targetEncoding == OutputEncoding::SDR_BT709;
  const bool activePq =
      active.identity.output.surfaceEncoding == OutputSurfaceEncoding::PQ &&
      active.identity.output.targetEncoding == OutputEncoding::PQ_BT2020;
  if (active.lifecycle != PresentationTargetLifecycle::ACTIVE ||
      preparing.lifecycle != PresentationTargetLifecycle::PREPARING ||
      preparing.useAdmission != PresentationTargetUseAdmission::CLOSED ||
      active.generation == preparing.generation || (!activeSdr && !activePq) ||
      preparing.identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      preparing.identity.output.targetEncoding != OutputEncoding::SDR_BT709 ||
      active.identity.surface != preparing.identity.surface ||
      active.identity.drawable != preparing.identity.drawable)
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  return m_coordinator.CloseActiveUseAdmission(active.generation, active.identity);
}

PresentationTargetCoordinatorResult
PresentationTargetAuthority::CloseActiveUseAdmissionForGuiSdrGeometrySuccessor(
    const PresentationTargetActivationTicket& ticket,
    const PresentationTargetIdentity& predecessorIdentity)
{
  std::scoped_lock lock(m_mutex);
  // Keep the exact ticket check and predecessor mutation in one authority transaction. The
  // geometry route differs from the same-drawable GUI route only in the drawable generation.
  if (!ticket.IsValid() || !m_activationTicket || *m_activationTicket != ticket)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (ticket.reaffirmsActive || !ticket.expectedActive || !predecessorIdentity.IsValid())
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  const auto snapshot = m_coordinator.Snapshot();
  if (!snapshot.active || !snapshot.preparing || snapshot.retiring ||
      snapshot.active->generation != *ticket.expectedActive ||
      snapshot.preparing->generation != ticket.generation ||
      snapshot.preparing->identity != ticket.identity)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (snapshot.active->identity != predecessorIdentity)
    return PresentationTargetCoordinatorResult::IDENTITY_MISMATCH;

  const auto& active = *snapshot.active;
  const auto& preparing = *snapshot.preparing;
  auto expectedSuccessor = active.identity;
  expectedSuccessor.drawable = preparing.identity.drawable;
  if (active.lifecycle != PresentationTargetLifecycle::ACTIVE ||
      preparing.lifecycle != PresentationTargetLifecycle::PREPARING ||
      preparing.useAdmission != PresentationTargetUseAdmission::CLOSED ||
      active.generation == preparing.generation ||
      active.identity.surface != preparing.identity.surface ||
      active.identity.drawable == preparing.identity.drawable ||
      expectedSuccessor != preparing.identity ||
      active.identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      preparing.identity.output.surfaceEncoding != OutputSurfaceEncoding::SDR ||
      active.identity.output.targetEncoding != OutputEncoding::SDR_BT709 ||
      preparing.identity.output.targetEncoding != OutputEncoding::SDR_BT709)
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  return m_coordinator.CloseActiveUseAdmission(active.generation, active.identity);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::MarkTerminal(
    PresentationTargetGeneration generation)
{
  std::scoped_lock lock(m_mutex);
  if (m_activationTicket)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
  return m_coordinator.MarkTerminal(generation);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::CancelPreparing(
    PresentationTargetGeneration generation,
    const PresentationTargetIdentity& identity)
{
  std::scoped_lock lock(m_mutex);
  if (!generation.IsValid() || !identity.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (m_activationTicket)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
  const auto snapshot = m_coordinator.Snapshot();
  if (!snapshot.preparing || snapshot.preparing->generation != generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (snapshot.preparing->identity != identity)
    return PresentationTargetCoordinatorResult::IDENTITY_MISMATCH;
  return m_coordinator.MarkTerminal(generation);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::CompleteRetirement(
    const PresentationTargetRetirementEvidence& evidence)
{
  std::scoped_lock lock(m_mutex);
  return m_coordinator.CompleteRetirement(evidence);
}

void PresentationTargetAuthority::Reset()
{
  std::scoped_lock lock(m_mutex);
  if (m_activationTicket)
    return;
  m_geometrySupersessionReceipt.reset();
  m_coordinator.Reset();
}

} // namespace KODI::VIDEO
