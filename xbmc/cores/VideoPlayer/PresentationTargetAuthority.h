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
  //! Publishes a fully-qualified backend-neutral semantic target atomically.
  [[nodiscard]] PresentationTargetCoordinatorResult PublishSemanticTarget(
      const PresentationTargetIdentity& identity);
  [[nodiscard]] PresentationTargetCoordinatorResult ActivateSuccessor(
      const PresentationTargetActivationEvidence& evidence,
      std::optional<PresentationTargetGeneration> expectedActive);
  [[nodiscard]] PresentationTargetCoordinatorResult Activate(
      PresentationTargetGeneration generation);
  [[nodiscard]] PresentationTargetCoordinatorResult BeginRetirement(
      PresentationTargetGeneration generation);
  [[nodiscard]] PresentationTargetCoordinatorResult MarkTerminal(
      PresentationTargetGeneration generation);
  [[nodiscard]] PresentationTargetCoordinatorResult CompleteRetirement(
      const PresentationTargetRetirementEvidence& evidence);
  void Reset();

private:
  mutable std::mutex m_mutex;
  PresentationTargetCoordinator m_coordinator;
};

} // namespace KODI::VIDEO
