/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "PresentationTargetCoordinator.h"

#include <mutex>
#include <optional>

namespace KODI::VIDEO
{

//! Application-lifetime, synchronized owner of the logical presentation target domain.
class PresentationTargetAuthority final
{
public:
  PresentationTargetAuthority() = default;
  PresentationTargetAuthority(const PresentationTargetAuthority&) = delete;
  PresentationTargetAuthority& operator=(const PresentationTargetAuthority&) = delete;

  [[nodiscard]] PresentationTargetCoordinatorSnapshot Snapshot() const;
  [[nodiscard]] std::optional<PresentationTargetGeneration> BeginPreparing(
      const PresentationTargetIdentity& identity);
  [[nodiscard]] PresentationTargetCoordinatorResult ReconcileCandidate(
      const PresentationTargetCandidateObservation& candidate);
  //! Legacy immediate-realization compatibility path. Native Vulkan geometry publication must
  //! use ReconcileCandidate() and obtain a physical activation ticket after WSI readiness.
  [[nodiscard]] PresentationTargetCoordinatorResult PublishSemanticTarget(
      const PresentationTargetIdentity& identity);
  [[nodiscard]] std::optional<PresentationTargetActivationTicket> PrepareActivation(
      const PresentationTargetActivationEvidence& evidence,
      std::optional<PresentationTargetGeneration> expectedActive);
  [[nodiscard]] bool IsActivationTicketCurrent(
      const PresentationTargetActivationTicket& ticket) const;
  [[nodiscard]] PresentationTargetCoordinatorResult CommitActivation(
      const PresentationTargetActivationTicket& ticket);
  [[nodiscard]] bool CancelActivation(const PresentationTargetActivationTicket& ticket);
  //! Atomically consumes the exact activation ticket and terminalizes its PREPARING candidate
  //! without changing the still-authoritative ACTIVE predecessor.
  [[nodiscard]] PresentationTargetCoordinatorResult AbandonActivation(
      const PresentationTargetActivationTicket& ticket);
  //! Consumes an exact no-predecessor activation ticket and atomically replaces its
  //! PREPARING target after the caller proves no first-presentation attempt was created.
  [[nodiscard]] PresentationTargetCoordinatorResult SupersedeUnpresentedActivation(
      const PresentationTargetActivationTicket& ticket,
      const PresentationTargetIdentity& successorIdentity);
  //! Supersede only an unsubmitted geometry replacement. The exact ACTIVE predecessor remains
  //! current while the obsolete PREPARING drawable is terminalized and its replacement begins.
  //! An exact retry of that mutation returns ACCEPTED only while the receipt's roles remain
  //! current and no newer activation ticket has been issued. It never grants activation.
  [[nodiscard]] PresentationTargetCoordinatorResult
  SupersedeUnpresentedGeometryReplacementActivation(
      const PresentationTargetActivationTicket& ticket,
      const PresentationTargetIdentity& successorIdentity);
  [[nodiscard]] PresentationTargetCoordinatorResult InvalidateActive(
      PresentationTargetGeneration generation);
  [[nodiscard]] PresentationTargetCoordinatorResult BeginRetirement(
      PresentationTargetGeneration generation);
  [[nodiscard]] PresentationTargetCoordinatorResult CloseActiveUseAdmission(
      PresentationTargetGeneration generation, const PresentationTargetIdentity& identity);
  //! GUI_ONLY SDR replacement may close the exact physically ACTIVE SDR or PQ predecessor's
  //! new-use admission while its PREPARING SDR successor holds the activation ticket. This is
  //! not physical promotion: CommitActivation remains separately gated by exact PRESENTED feedback.
  [[nodiscard]] PresentationTargetCoordinatorResult CloseActiveUseAdmissionForGuiSdrSuccessor(
      const PresentationTargetActivationTicket& ticket,
      const PresentationTargetIdentity& predecessorIdentity);
  //! GUI_ONLY SDR geometry replacement may close admission on the exact ACTIVE predecessor
  //! while its drawable-only PREPARING successor holds the activation ticket. Physical
  //! promotion remains gated by the successor's exact PRESENTED feedback.
  [[nodiscard]] PresentationTargetCoordinatorResult
  CloseActiveUseAdmissionForGuiSdrGeometrySuccessor(
      const PresentationTargetActivationTicket& ticket,
      const PresentationTargetIdentity& predecessorIdentity);
  [[nodiscard]] PresentationTargetCoordinatorResult MarkTerminal(
      PresentationTargetGeneration generation);
  //! Cancels only the exact PREPARING target; ACTIVE/RETIRING and replacement targets are untouched.
  [[nodiscard]] PresentationTargetCoordinatorResult CancelPreparing(
      PresentationTargetGeneration generation,
      const PresentationTargetIdentity& identity);
  [[nodiscard]] PresentationTargetCoordinatorResult CompleteRetirement(
      const PresentationTargetRetirementEvidence& evidence);
  void Reset();

private:
  mutable std::mutex m_mutex;
  PresentationTargetCoordinator m_coordinator;
  std::optional<PresentationTargetActivationTicket> m_activationTicket;
  // Exact non-authorizing receipt for the geometry supersession mutation. The next
  // activation ticket or a change of either target role makes replay ineligible.
  struct GeometrySupersessionReceipt
  {
    PresentationTargetActivationTicket retiredTicket;
    PresentationTargetGeneration successorGeneration;
    PresentationTargetIdentity successorIdentity;
  };
  std::optional<GeometrySupersessionReceipt> m_geometrySupersessionReceipt;
  std::uint64_t m_activationTicketSerial{};
};

} // namespace KODI::VIDEO
