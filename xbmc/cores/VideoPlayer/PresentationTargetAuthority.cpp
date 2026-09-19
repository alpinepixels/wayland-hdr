/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PresentationTargetAuthority.h"

namespace KODI::VIDEO
{

PresentationTargetCoordinatorSnapshot PresentationTargetAuthority::Snapshot() const
{
  std::scoped_lock lock(m_mutex);
  return m_coordinator.Snapshot();
}

std::optional<PresentationTargetGeneration> PresentationTargetAuthority::BeginPreparing(
    const PresentationTargetIdentity& identity)
{
  std::scoped_lock lock(m_mutex);
  return m_coordinator.BeginPreparing(identity);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::ReconcileCandidate(
    const PresentationTargetCandidateObservation& candidate)
{
  std::scoped_lock lock(m_mutex);
  return m_coordinator.ReconcileCandidate(candidate);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::PublishSemanticTarget(
    const PresentationTargetIdentity& identity)
{
  if (!identity.IsValid())
    return PresentationTargetCoordinatorResult::INVALID_IDENTITY;

  std::scoped_lock lock(m_mutex);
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

  const PresentationTargetActivationEvidence evidence{
      after.preparing->generation,
      identity,
      PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY,
      PresentationTargetReadiness::READY};
  return m_coordinator.ActivateSuccessor(
      evidence, before.active ? std::optional{before.active->generation} : std::nullopt);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::ActivateSuccessor(
    const PresentationTargetActivationEvidence& evidence,
    std::optional<PresentationTargetGeneration> expectedActive)
{
  std::scoped_lock lock(m_mutex);
  return m_coordinator.ActivateSuccessor(evidence, expectedActive);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::Activate(
    PresentationTargetGeneration generation)
{
  std::scoped_lock lock(m_mutex);
  return m_coordinator.Activate(generation);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::BeginRetirement(
    PresentationTargetGeneration generation)
{
  std::scoped_lock lock(m_mutex);
  return m_coordinator.BeginRetirement(generation);
}

PresentationTargetCoordinatorResult PresentationTargetAuthority::MarkTerminal(
    PresentationTargetGeneration generation)
{
  std::scoped_lock lock(m_mutex);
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
  m_coordinator.Reset();
}

} // namespace KODI::VIDEO
