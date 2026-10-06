/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationTargetUseCorrelation.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{

enum class PresentationTargetLifecycle
{
  PREPARING,
  ACTIVE,
  RETIRING,
  TERMINAL,
};

enum class PresentationTargetUseAdmission
{
  CLOSED,
  OPEN,
};

enum class PresentationTargetCandidateAvailability
{
  UNKNOWN,
  UNAVAILABLE,
  AVAILABLE,
};

struct PresentationTargetCandidateObservation
{
  PresentationTargetCandidateAvailability availability{
      PresentationTargetCandidateAvailability::UNKNOWN};
  std::optional<PresentationTargetIdentity> identity;
  //! Explicit application/output transition intent may require a fresh target generation even
  //! when the target's semantic identity equals the physically ACTIVE predecessor.
  bool successorRequired{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return availability == PresentationTargetCandidateAvailability::AVAILABLE && identity &&
           identity->IsValid();
  }
};

enum class PresentationTargetReadiness
{
  UNKNOWN,
  NOT_READY,
  READY,
};

struct PresentationTargetActivationEvidence
{
  PresentationTargetGeneration generation;
  PresentationTargetIdentity identity;
  PresentationTargetReadiness candidateCurrent{PresentationTargetReadiness::UNKNOWN};
  PresentationTargetReadiness output{PresentationTargetReadiness::UNKNOWN};
  PresentationTargetReadiness realization{PresentationTargetReadiness::UNKNOWN};
};

//! One-use authorization issued by the presentation conductor for an exact role handoff.
struct PresentationTargetActivationTicket
{
  PresentationTargetGeneration generation;
  PresentationTargetIdentity identity;
  std::optional<PresentationTargetGeneration> expectedActive;
  std::uint64_t serial{};
  bool reaffirmsActive{};

  [[nodiscard]] bool IsValid() const
  {
    return generation.IsValid() && identity.IsValid() && serial != 0;
  }
  friend bool operator==(const PresentationTargetActivationTicket&,
                         const PresentationTargetActivationTicket&) = default;
};

enum class PresentationTargetRetirementEvidenceState
{
  UNKNOWN,
  OUTSTANDING,
  COMPLETE,
};

struct PresentationTargetRetirementEvidence
{
  PresentationTargetGeneration generation;
  std::optional<PresentationTargetIdentity> identity;
  PresentationTargetRetirementEvidenceState frameReferences{
      PresentationTargetRetirementEvidenceState::UNKNOWN};
  PresentationTargetRetirementEvidenceState guiReferences{
      PresentationTargetRetirementEvidenceState::UNKNOWN};
  PresentationTargetRetirementEvidenceState realization{
      PresentationTargetRetirementEvidenceState::UNKNOWN};
  PresentationTargetRetirementEvidenceState output{
      PresentationTargetRetirementEvidenceState::UNKNOWN};
};

struct PresentationTargetInstance
{
  PresentationTargetIdentity identity;
  PresentationTargetGeneration generation;
  PresentationTargetLifecycle lifecycle{PresentationTargetLifecycle::PREPARING};
  PresentationTargetUseAdmission useAdmission{PresentationTargetUseAdmission::CLOSED};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return identity.IsValid() && generation.IsValid();
  }

  [[nodiscard]] bool AdmitsNewUse() const
  {
    return lifecycle == PresentationTargetLifecycle::ACTIVE &&
           useAdmission == PresentationTargetUseAdmission::OPEN;
  }
};

struct PresentationTargetCoordinatorSnapshot
{
  std::optional<PresentationTargetInstance> preparing;
  std::optional<PresentationTargetInstance> active;
  std::optional<PresentationTargetInstance> retiring;
  std::optional<PresentationTargetInstance> terminal;

  [[nodiscard]] bool IsUnavailable() const
  {
    return !preparing && !active && !retiring;
  }
};

enum class PresentationTargetCoordinatorResult
{
  ACCEPTED,
  INVALID_IDENTITY,
  SLOT_OCCUPIED,
  STALE_GENERATION,
  INVALID_STATE,
  GENERATION_EXHAUSTED,
  CANDIDATE_UNKNOWN,
  CANDIDATE_UNAVAILABLE,
  IDENTITY_MISMATCH,
  ACTIVATION_NOT_READY,
  RETIREMENT_SLOT_OCCUPIED,
  RETIREMENT_EVIDENCE_UNKNOWN,
  RETIREMENT_EVIDENCE_OUTSTANDING,
  NEW_USE_OPEN,
};

struct PresentationTargetCoordinatorGenerationState
{
  std::uint64_t lastGeneration{0};
};

//! Lock-agnostic owner of common target instances and publication generations.
class PresentationTargetCoordinator
{
public:
  explicit PresentationTargetCoordinator(
      PresentationTargetCoordinatorGenerationState generations = {})
    : m_lastGeneration(generations.lastGeneration)
  {
  }

  [[nodiscard]] PresentationTargetCoordinatorSnapshot Snapshot() const;

  //! Creates one bounded preparing successor and allocates its generation atomically.
  [[nodiscard]] std::optional<PresentationTargetGeneration> BeginPreparing(
      const PresentationTargetIdentity& identity);

  [[nodiscard]] PresentationTargetCoordinatorResult ReconcileCandidate(
      const PresentationTargetCandidateObservation& candidate);
  //! Atomically terminalizes the exact unpresented PREPARING candidate and creates its successor.
  [[nodiscard]] PresentationTargetCoordinatorResult SupersedePreparingCandidate(
      PresentationTargetGeneration expectedGeneration,
      const PresentationTargetIdentity& expectedIdentity,
      const PresentationTargetIdentity& successorIdentity);

  [[nodiscard]] PresentationTargetCoordinatorResult ActivateSuccessor(
      const PresentationTargetActivationEvidence& evidence,
      std::optional<PresentationTargetGeneration> expectedActive);

  [[nodiscard]] PresentationTargetCoordinatorResult Activate(
      PresentationTargetGeneration generation);
  [[nodiscard]] PresentationTargetCoordinatorResult InvalidateActive(
      PresentationTargetGeneration generation);
  [[nodiscard]] PresentationTargetCoordinatorResult BeginRetirement(
      PresentationTargetGeneration generation);
  //! Closes new-use admission without changing the physical ACTIVE role. Used when an
  //! irreversible backend transition retires this target's live backing before a successor is
  //! physically proven.
  [[nodiscard]] PresentationTargetCoordinatorResult CloseActiveUseAdmission(
      PresentationTargetGeneration generation, const PresentationTargetIdentity& identity);
  [[nodiscard]] PresentationTargetCoordinatorResult MarkTerminal(
      PresentationTargetGeneration generation);

  [[nodiscard]] PresentationTargetCoordinatorResult CompleteRetirement(
      const PresentationTargetRetirementEvidence& evidence);


  //! Clears current roles and the terminal tombstone without recycling generations.
  void Reset();

private:
  [[nodiscard]] std::optional<PresentationTargetGeneration> AllocateGeneration();

  std::optional<PresentationTargetInstance> m_preparing;
  std::optional<PresentationTargetInstance> m_active;
  std::optional<PresentationTargetInstance> m_retiring;
  std::optional<PresentationTargetInstance> m_terminal;
  std::uint64_t m_lastGeneration{0};
};

[[nodiscard]] PresentationTargetCoordinatorResult QualifyPresentationTargetRetirement(
    const PresentationTargetCoordinatorSnapshot& snapshot,
    const PresentationTargetRetirementEvidence& evidence);


} // namespace KODI::VIDEO
