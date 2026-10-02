/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetCoordinator.h"

#include <limits>
#include <utility>

namespace KODI::VIDEO
{

namespace
{
bool IsReady(PresentationTargetReadiness value)
{
  return value == PresentationTargetReadiness::READY;
}

} // namespace

PresentationTargetCoordinatorSnapshot PresentationTargetCoordinator::Snapshot() const
{
  return {m_preparing, m_active, m_retiring, m_terminal};
}

std::optional<PresentationTargetGeneration> PresentationTargetCoordinator::AllocateGeneration()
{
  if (m_lastGeneration == std::numeric_limits<std::uint64_t>::max())
    return std::nullopt;

  return PresentationTargetGeneration{++m_lastGeneration};
}

std::optional<PresentationTargetGeneration> PresentationTargetCoordinator::BeginPreparing(
    const PresentationTargetIdentity& identity)
{
  if (!identity.IsValid() || m_preparing)
    return std::nullopt;

  const auto generation = AllocateGeneration();
  if (!generation)
    return std::nullopt;

  m_preparing = PresentationTargetInstance{
      identity, *generation, PresentationTargetLifecycle::PREPARING,
      PresentationTargetUseAdmission::CLOSED};
  return generation;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::ReconcileCandidate(
    const PresentationTargetCandidateObservation& candidate)
{
  if (candidate.availability == PresentationTargetCandidateAvailability::UNKNOWN)
  {
    return PresentationTargetCoordinatorResult::CANDIDATE_UNKNOWN;
  }

  if (candidate.availability == PresentationTargetCandidateAvailability::UNAVAILABLE)
  {
    if (m_preparing)
    {
      const auto generation = m_preparing->generation;
      (void)MarkTerminal(generation);
    }
    return PresentationTargetCoordinatorResult::CANDIDATE_UNAVAILABLE;
  }

  if (!candidate.IsStructurallyValid())
    return PresentationTargetCoordinatorResult::INVALID_IDENTITY;

  if (m_active && m_active->lifecycle == PresentationTargetLifecycle::ACTIVE &&
      m_active->identity == *candidate.identity)
  {
    // Once admission is explicitly closed while the physical target remains ACTIVE, an
    // observation of the same semantic identity is not evidence that its backing is usable again.
    // Only a physical successor activation may replace this exact closed target.
    return PresentationTargetCoordinatorResult::ACCEPTED;
  }

  if (m_preparing)
  {
    if (m_preparing->identity == *candidate.identity)
      return PresentationTargetCoordinatorResult::ACCEPTED;

    const auto staleGeneration = m_preparing->generation;
    (void)MarkTerminal(staleGeneration);
  }

  return BeginPreparing(*candidate.identity)
             ? PresentationTargetCoordinatorResult::ACCEPTED
             : PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::ActivateSuccessor(
    const PresentationTargetActivationEvidence& evidence,
    std::optional<PresentationTargetGeneration> expectedActive)
{
  if (!evidence.generation.IsValid() || !evidence.identity.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!IsReady(evidence.candidateCurrent) || !IsReady(evidence.output) ||
      !IsReady(evidence.realization))
    return PresentationTargetCoordinatorResult::ACTIVATION_NOT_READY;
  if (!m_preparing || m_preparing->generation != evidence.generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (m_preparing->identity != evidence.identity)
    return PresentationTargetCoordinatorResult::IDENTITY_MISMATCH;
  if (expectedActive && (!m_active || m_active->generation != *expectedActive))
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!expectedActive && m_active)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;
  if (m_active && m_retiring)
    return PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED;

  if (m_active)
  {
    m_active->useAdmission = PresentationTargetUseAdmission::CLOSED;
    auto oldActive = std::move(*m_active);
    m_active.reset();
    oldActive.lifecycle = PresentationTargetLifecycle::RETIRING;
    m_retiring = std::move(oldActive);
  }

  auto successor = std::move(*m_preparing);
  m_preparing.reset();
  successor.lifecycle = PresentationTargetLifecycle::ACTIVE;
  successor.useAdmission = PresentationTargetUseAdmission::OPEN;
  m_active = std::move(successor);
  return PresentationTargetCoordinatorResult::ACCEPTED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::Activate(
    PresentationTargetGeneration generation)
{
  if (!generation.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (m_terminal && m_terminal->generation == generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!m_preparing || m_preparing->generation != generation)
    return m_preparing ? PresentationTargetCoordinatorResult::STALE_GENERATION
                       : PresentationTargetCoordinatorResult::INVALID_STATE;
  if (m_active)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;

  auto instance = std::move(*m_preparing);
  m_preparing.reset();
  instance.lifecycle = PresentationTargetLifecycle::ACTIVE;
  instance.useAdmission = PresentationTargetUseAdmission::OPEN;
  m_active = std::move(instance);
  return PresentationTargetCoordinatorResult::ACCEPTED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::BeginRetirement(
    PresentationTargetGeneration generation)
{
  if (!generation.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (m_terminal && m_terminal->generation == generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!m_active || m_active->generation != generation)
    return m_active ? PresentationTargetCoordinatorResult::STALE_GENERATION
                    : PresentationTargetCoordinatorResult::INVALID_STATE;
  if (m_retiring)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;

  auto instance = std::move(*m_active);
  m_active.reset();
  instance.lifecycle = PresentationTargetLifecycle::RETIRING;
  instance.useAdmission = PresentationTargetUseAdmission::CLOSED;
  m_retiring = std::move(instance);
  return PresentationTargetCoordinatorResult::ACCEPTED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::CloseActiveUseAdmission(
    PresentationTargetGeneration generation, const PresentationTargetIdentity& identity)
{
  if (!generation.IsValid() || !identity.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!m_active || m_active->generation != generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (m_active->identity != identity)
    return PresentationTargetCoordinatorResult::IDENTITY_MISMATCH;
  if (m_active->lifecycle != PresentationTargetLifecycle::ACTIVE)
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  m_active->useAdmission = PresentationTargetUseAdmission::CLOSED;
  return PresentationTargetCoordinatorResult::ACCEPTED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::InvalidateActive(
    PresentationTargetGeneration generation)
{
  if (!generation.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!m_active || m_active->generation != generation)
    return m_active ? PresentationTargetCoordinatorResult::STALE_GENERATION
                    : PresentationTargetCoordinatorResult::INVALID_STATE;
  if (m_retiring)
    return PresentationTargetCoordinatorResult::RETIREMENT_SLOT_OCCUPIED;

  auto instance = std::move(*m_active);
  m_active.reset();
  instance.lifecycle = PresentationTargetLifecycle::RETIRING;
  instance.useAdmission = PresentationTargetUseAdmission::CLOSED;
  m_retiring = std::move(instance);
  return PresentationTargetCoordinatorResult::ACCEPTED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::MarkTerminal(
    PresentationTargetGeneration generation)
{
  if (!generation.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  if (m_preparing && m_preparing->generation == generation)
  {
    auto instance = std::move(*m_preparing);
    m_preparing.reset();
    instance.lifecycle = PresentationTargetLifecycle::TERMINAL;
    instance.useAdmission = PresentationTargetUseAdmission::CLOSED;
    m_terminal = std::move(instance);
    return PresentationTargetCoordinatorResult::ACCEPTED;
  }

  if (m_retiring && m_retiring->generation == generation)
  {
    auto instance = std::move(*m_retiring);
    m_retiring.reset();
    instance.lifecycle = PresentationTargetLifecycle::TERMINAL;
    instance.useAdmission = PresentationTargetUseAdmission::CLOSED;
    m_terminal = std::move(instance);
    return PresentationTargetCoordinatorResult::ACCEPTED;
  }

  if (m_active && m_active->generation == generation)
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  if (m_terminal && m_terminal->generation == generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  return PresentationTargetCoordinatorResult::STALE_GENERATION;
}

void PresentationTargetCoordinator::Reset()
{
  m_preparing.reset();
  m_active.reset();
  m_retiring.reset();
  m_terminal.reset();
}

PresentationTargetCoordinatorResult QualifyPresentationTargetRetirement(
    const PresentationTargetCoordinatorSnapshot& snapshot,
    const PresentationTargetRetirementEvidence& evidence)
{
  if (!evidence.generation.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!snapshot.retiring || snapshot.retiring->generation != evidence.generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (evidence.identity && *evidence.identity != snapshot.retiring->identity)
    return PresentationTargetCoordinatorResult::IDENTITY_MISMATCH;
  if (snapshot.retiring->useAdmission != PresentationTargetUseAdmission::CLOSED)
    return PresentationTargetCoordinatorResult::NEW_USE_OPEN;

  const auto states = {evidence.frameReferences, evidence.guiReferences, evidence.realization,
                       evidence.output};
  for (const auto state : states)
  {
    if (state == PresentationTargetRetirementEvidenceState::UNKNOWN)
      return PresentationTargetCoordinatorResult::RETIREMENT_EVIDENCE_UNKNOWN;
    if (state == PresentationTargetRetirementEvidenceState::OUTSTANDING)
      return PresentationTargetCoordinatorResult::RETIREMENT_EVIDENCE_OUTSTANDING;
  }
  return PresentationTargetCoordinatorResult::ACCEPTED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::CompleteRetirement(
    const PresentationTargetRetirementEvidence& evidence)
{
  const auto result = QualifyPresentationTargetRetirement(Snapshot(), evidence);
  if (result != PresentationTargetCoordinatorResult::ACCEPTED)
    return result;
  return MarkTerminal(evidence.generation);
}

} // namespace KODI::VIDEO
