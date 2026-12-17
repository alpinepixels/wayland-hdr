/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ActiveOutputAuthorityTarget.h"
#include "cores/VideoPlayer/VideoOutputPreparationProducer.h"
#include "cores/VideoPlayer/VideoOutputAuthority.h"

#include <functional>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

// Physical EGL surface selection is a separate, generation-qualified stage
// after logical output-policy acceptance. PENDING means the old physical
// lifetime was invalidated and only the RenderManager-issued successor may
// continue to preparation/attachment.
enum class QualifiedOutputSurfaceTransitionStatus
{
  ACCEPTED,
  PENDING,
  REJECTED,
  STALE,
};

// Physical surface validity and qualified video authority deliberately have
// different outcomes. GUI_CONTROL is a known-good control surface after a
// failed video transition; it is never authority to present that video's
// rejected target.
enum class OutputPresentationAdmission
{
  NONE,
  GUI_CONTROL,
  VIDEO_AND_GUI,
};

[[nodiscard]] constexpr bool AllowsGuiPresentation(OutputPresentationAdmission admission)
{
  return admission != OutputPresentationAdmission::NONE;
}

[[nodiscard]] constexpr bool AllowsQualifiedVideoPresentation(
    OutputPresentationAdmission admission)
{
  return admission == OutputPresentationAdmission::VIDEO_AND_GUI;
}

using QualifiedOutputSurfaceTransitionHandler = std::function<
    QualifiedOutputSurfaceTransitionStatus(
        const KODI::VIDEO::CurrentOutputAuthorizationCommand& command)>;

struct QualifiedOutputSurfaceTransitionDecision
{
  QualifiedOutputSurfaceTransitionStatus status{QualifiedOutputSurfaceTransitionStatus::REJECTED};
  std::optional<KODI::VIDEO::OutputSurfaceEncoding> requiredEncoding;
};

// A replacement publishes this immutable record only after the new EGL
// surface is current and its output-preparation lifetime is AVAILABLE. Its
// originating command is deliberately retained separately from a successor:
// the successor must prove that it is adopting this exact physical lifetime,
// not merely another PQ/HLG surface that happens to have the same encoding.
enum class QualifiedOutputSurfaceSuccessorState
{
  AWAITING_EXACT_SUCCESSOR,
  ADOPTED,
};

struct QualifiedOutputSurfaceLifetime
{
  KODI::VIDEO::CurrentOutputAuthorizationCommand originatingCommand;
  uint64_t surfacePublicationGeneration{0};
  KODI::VIDEO::OutputSurfaceEncoding encoding{KODI::VIDEO::OutputSurfaceEncoding::SDR};
  QualifiedOutputSurfaceSuccessorState successorState{
      QualifiedOutputSurfaceSuccessorState::AWAITING_EXACT_SUCCESSOR};

  [[nodiscard]] bool IsValid() const
  {
    return originatingCommand.IsTransportValid() && surfacePublicationGeneration != 0;
  }
};

// GUI_CONTROL permits the application-control surface after startup or a
// rejected HDR transition. A successfully replaced surface is different: its
// new default framebuffer must not become visible before the exact successor
// has adopted this physical lifetime. This derives physical presentation
// permission from the one existing successor authority; it does not create a
// separate presentation owner.
[[nodiscard]] constexpr bool AllowsPhysicalSurfacePresentation(
    OutputPresentationAdmission admission,
    const std::optional<QualifiedOutputSurfaceLifetime>& qualifiedLifetime)
{
  return AllowsGuiPresentation(admission) &&
         (!qualifiedLifetime ||
          qualifiedLifetime->successorState !=
              QualifiedOutputSurfaceSuccessorState::AWAITING_EXACT_SUCCESSOR);
}

enum class QualifiedOutputSurfaceAlreadyCurrentStatus
{
  ACCEPTED,
  STALE,
  REJECTED,
};

// Output-command equality is a common video semantic. Wayland consumes the
// shared comparison while retaining ownership of all physical realization
// and surface-lifetime proof.
using KODI::VIDEO::HasSameQualifiedOutputCommand;
using KODI::VIDEO::HasSameQualifiedPhysicalAuthorization;
using KODI::VIDEO::HasSameQualifiedPhysicalOutput;

// This is a read-only projection of the existing Wayland physical authorities.
// It does not publish state, mutate a lifetime, or perform native work. The
// window-system adapter supplies the current observations it already owns.
[[nodiscard]] inline KODI::VIDEO::QualifiedOutputPresentationReadiness
QualifyQualifiedOutputPresentationReadiness(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    OutputPresentationAdmission admission,
    const std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>& currentCommand,
    const std::optional<WaylandAuthoritativeActiveOutputSnapshot>& activeOutput,
    const KODI::VIDEO::OutputSurfacePreparationProducerSnapshot& currentSurface,
    const std::optional<QualifiedOutputSurfaceLifetime>& qualifiedLifetime)
{
  using Readiness = KODI::VIDEO::QualifiedOutputPresentationReadiness;

  if (!command.IsTransportValid() ||
      !KODI::VIDEO::ResolveQualifiedOutputSurfaceEncoding(command.policy.desiredOutput))
    return Readiness::UNKNOWN;

  if (admission != OutputPresentationAdmission::VIDEO_AND_GUI)
    return Readiness::NOT_READY;

  if (!currentCommand)
    return Readiness::NOT_READY;
  if (!currentCommand->IsTransportValid())
    return Readiness::UNKNOWN;
  if (!HasSameQualifiedOutputCommand(command, *currentCommand))
    return Readiness::NOT_READY;

  if (!activeOutput || !activeOutput->IsValid())
    return Readiness::UNKNOWN;
  if (!HasSameQualifiedPhysicalAuthorization(activeOutput->identity.authorization,
                                              command.authorization))
    return Readiness::NOT_READY;

  const auto requiredEncoding = KODI::VIDEO::ResolveQualifiedOutputSurfaceEncoding(
      command.policy.desiredOutput);
  if (!requiredEncoding || !currentSurface.IsValid())
    return Readiness::UNKNOWN;
  if (currentSurface.facts.availability !=
      KODI::VIDEO::OutputPreparationAvailability::AVAILABLE)
    return Readiness::NOT_READY;
  if (currentSurface.facts.encoding != *requiredEncoding)
    return Readiness::NOT_READY;

  const bool activeKindMatches =
      (*requiredEncoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
       currentSurface.facts.encoding == KODI::VIDEO::OutputSurfaceEncoding::SDR &&
       activeOutput->state == WaylandAuthoritativeActiveOutputState::SDR_UNSET_ACTIVE &&
       activeOutput->identity.IsSdrUnset()) ||
      (*requiredEncoding != KODI::VIDEO::OutputSurfaceEncoding::SDR &&
       currentSurface.facts.encoding != KODI::VIDEO::OutputSurfaceEncoding::SDR &&
       activeOutput->state ==
           WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE &&
       activeOutput->identity.IsImageDescription());
  if (!activeKindMatches)
    return Readiness::NOT_READY;

  if (qualifiedLifetime &&
      (qualifiedLifetime->successorState != QualifiedOutputSurfaceSuccessorState::ADOPTED ||
       qualifiedLifetime->surfacePublicationGeneration != currentSurface.publicationGeneration))
    return Readiness::NOT_READY;

  return Readiness::READY;
}

// This is the complete pre-swap admission predicate for a qualified video
// draw.  The inputs are observations already validated by their respective
// authorities; this helper only combines them and creates no new authority.
[[nodiscard]] constexpr bool IsQualifiedVideoPresentCandidate(
    bool hasExactDrawToken,
    OutputPresentationAdmission admission,
    bool activeOutputMatches,
    QualifiedOutputSurfaceTransitionStatus surfaceTransition,
    bool replacementLifetimeAccepted,
    bool surfaceIsAvailable,
    bool outputCommandMatches)
{
  return hasExactDrawToken && admission == OutputPresentationAdmission::VIDEO_AND_GUI &&
         activeOutputMatches &&
         surfaceTransition == QualifiedOutputSurfaceTransitionStatus::ACCEPTED &&
         replacementLifetimeAccepted && surfaceIsAvailable && outputCommandMatches;
}

// This validates the successor's physical adoption only. Preparation,
// image-description attachment, and active-output commit remain separate
// exact stages. There is no encoding-only shortcut: the successor must retain
// the same presentation identity and renderer/display/settings authority and
// must observe the exact published replacement lifetime.
[[nodiscard]] inline QualifiedOutputSurfaceAlreadyCurrentStatus
ClassifyQualifiedOutputSurfaceAlreadyCurrent(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& successor,
    const KODI::VIDEO::OutputSurfacePreparationProducerSnapshot& currentSurface,
    const QualifiedOutputSurfaceLifetime& lifetime,
    OutputPresentationAdmission admission)
{
  if (!successor.IsTransportValid() || !lifetime.IsValid())
    return QualifiedOutputSurfaceAlreadyCurrentStatus::REJECTED;

  const auto required = KODI::VIDEO::ResolveQualifiedOutputSurfaceEncoding(
      successor.policy.desiredOutput);
  if (!required || !currentSurface.IsValid() ||
      currentSurface.facts.availability !=
          KODI::VIDEO::OutputPreparationAvailability::AVAILABLE ||
      !AllowsGuiPresentation(admission))
  {
    return QualifiedOutputSurfaceAlreadyCurrentStatus::REJECTED;
  }

  if (successor.mailboxGeneration <= lifetime.originatingCommand.mailboxGeneration ||
      successor.qualificationGeneration <= lifetime.originatingCommand.qualificationGeneration ||
      currentSurface.publicationGeneration != lifetime.surfacePublicationGeneration ||
      currentSurface.facts.encoding != lifetime.encoding || *required != lifetime.encoding ||
      !HasSameQualifiedPhysicalAuthorization(successor.authorization,
                                              lifetime.originatingCommand.authorization) ||
      successor.policy.rendererGeneration != lifetime.originatingCommand.policy.rendererGeneration ||
      successor.policy.displayGeneration != lifetime.originatingCommand.policy.displayGeneration ||
      successor.policy.settingsGeneration != lifetime.originatingCommand.policy.settingsGeneration ||
      !HasSameQualifiedPhysicalOutput(successor.policy.desiredOutput,
                                      lifetime.originatingCommand.policy.desiredOutput))
  {
    return QualifiedOutputSurfaceAlreadyCurrentStatus::STALE;
  }

  return QualifiedOutputSurfaceAlreadyCurrentStatus::ACCEPTED;
}

// This is the immutable admission decision. It has no EGL, Wayland protocol,
// or renderer side effect, making the stale-before-mutation rule testable.
[[nodiscard]] inline QualifiedOutputSurfaceTransitionDecision
ClassifyQualifiedOutputSurfaceTransition(
    const KODI::VIDEO::CurrentOutputAuthorizationCommand& command,
    const KODI::VIDEO::OutputSurfacePreparationProducerSnapshot& currentSurface,
    const std::optional<KODI::VIDEO::CurrentOutputAuthorizationCommand>& priorCommand)
{
  if (!command.IsTransportValid())
    return {};

  const auto required = KODI::VIDEO::ResolveQualifiedOutputSurfaceEncoding(command.policy.desiredOutput);
  if (!required)
    return {};

  // Mailbox and qualification generations are monotonic only within the
  // RenderManager/output-authorization lifetime that produced them. A newly
  // constructed playback manager legitimately starts them again at one while
  // this persistent Wayland physical surface still retains the completed
  // system-neutral SDR command from the previous playback. Comparing those
  // unrelated counters would reject a fresh HDR authorization as stale. The
  // ColorManager coordinator remains the exact-current gate across distinct
  // authorizations; within one authorization, these counters retain their
  // strict stale-before-mutation meaning.
  if (priorCommand &&
      HasSameQualifiedPhysicalAuthorization(command.authorization, priorCommand->authorization) &&
      (command.qualificationGeneration < priorCommand->qualificationGeneration ||
       (command.qualificationGeneration == priorCommand->qualificationGeneration &&
        command.mailboxGeneration < priorCommand->mailboxGeneration)))
  {
    return {QualifiedOutputSurfaceTransitionStatus::STALE, required};
  }

  if (currentSurface.IsValid() &&
      currentSurface.facts.availability == KODI::VIDEO::OutputPreparationAvailability::AVAILABLE &&
      currentSurface.facts.encoding == *required)
  {
    return {QualifiedOutputSurfaceTransitionStatus::ACCEPTED, required};
  }

  return {QualifiedOutputSurfaceTransitionStatus::PENDING, required};
}

} // namespace KODI::WINDOWING::WAYLAND
