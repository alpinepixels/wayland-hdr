/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoColorPolicy.h"
#include "VideoDecoderRoute.h"
#include "windowing/DisplayAdaptation.h"
#include "VideoPresentationGeometry.h"
#include "VideoExecutionScanState.h"
#include "ImportedVideoRepresentation.h"
#include "VideoScaleRelationship.h"
#include "VideoRealizedOutputObservation.h"
#include "VideoOutputAuthority.h"
#include "VideoOutputPreparationCollector.h"
#include "VideoSourceQualification.h"
#include "PresentationTargetCoordinator.h"
#include "cores/IPlayer.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"
#include "cores/VideoPlayer/VideoRenderers/VideoPresentationWorkTicket.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoSettings.h"

#include <array>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace KODI::VIDEO
{

// ERENDERFEATURE has no sentinel. Keep this count in sync while
// RENDERFEATURE_TONEMAP remains the current final enumerator.
inline constexpr std::size_t RENDER_FEATURE_CAPABILITY_COUNT =
    static_cast<std::size_t>(RENDERFEATURE_TONEMAP) + 1;

struct VideoPresentationGeometry
{
  CRect source;
  CRect destination;
  CRect view;
  unsigned int orientation{0};
};

enum class VideoPresentationFactAvailability
{
  NOT_COLLECTED,
  AVAILABLE,
  NOT_APPLICABLE,
  AUTHORITY_UNAVAILABLE,
};

struct RendererPresentationCapabilities
{
  // This identifies the renderer instance lifetime, not the colour-policy
  // semantic generation held inside colorCapabilities.
  uint64_t rendererExecutionGeneration{0};
  std::optional<int> activeRenderMethod;
  // Exact factory ID of the successfully configured renderer for this execution
  // lifetime. This is not the requested renderer setting or graphics API.
  // It remains absent for PreInit, failed and stale configuration transactions.
  std::optional<std::string> selectedRendererId;
  // Colour capability authority is published independently by the colour
  // policy snapshot owner and is joined only when its generation matches the
  // exact current frame.
  std::optional<RendererColorCapabilities> colorCapabilities;
  std::optional<std::bitset<RENDER_FEATURE_CAPABILITY_COUNT>> renderFeatures;
  std::optional<std::bitset<static_cast<std::size_t>(VS_SCALINGMETHOD_MAX)>> scalingMethods;
  // The authoritative renderer-side deinterlace capability list is not yet
  // collected by this contract. The status keeps that fact distinct from a
  // renderer which has no deinterlace capability.
  std::optional<std::bitset<static_cast<std::size_t>(VS_INTERLACEMETHOD_MAX)>> deinterlaceMethods;
  VideoPresentationFactAvailability deinterlaceMethodsAvailability{
      VideoPresentationFactAvailability::NOT_COLLECTED};

  [[nodiscard]] std::optional<bool> Supports(ERENDERFEATURE feature) const noexcept
  {
    if (!renderFeatures)
      return std::nullopt;

    const std::size_t index = static_cast<std::size_t>(feature);
    if (index >= renderFeatures->size())
      return false;

    return renderFeatures->test(index);
  }

  [[nodiscard]] std::optional<bool> Supports(ESCALINGMETHOD method) const noexcept
  {
    if (!scalingMethods)
      return std::nullopt;

    const std::size_t index = static_cast<std::size_t>(method);
    if (index >= scalingMethods->size())
      return false;

    return scalingMethods->test(index);
  }

  [[nodiscard]] std::optional<bool> Supports(EINTERLACEMETHOD method) const noexcept
  {
    if (!deinterlaceMethods)
      return std::nullopt;

    const std::size_t index = static_cast<std::size_t>(method);
    if (index >= deinterlaceMethods->size())
      return false;

    return deinterlaceMethods->test(index);
  }

  [[nodiscard]] std::optional<bool> HasDeinterlaceCapability(EINTERLACEMETHOD method) const noexcept
  {
    return Supports(method);
  }
};

struct EarlyVideoSelectionWindow
{
  double distanceToNearDueUs{};
  double displayPeriodUs{};
  VideoPictureIdentity presentedSource;
  RenderFrameHandle current;
  RenderFrameHandle next;
  uint64_t lifecycleGeneration{};
  uint64_t timelineGeneration{};
  uint64_t playbackGeneration{};
  uint64_t observationGeneration{};
  bool lateCadenceSide{false}; // Existing SDR certificate.
  bool lateHdr10CadenceSide{false}; // Exact ordinary progressive HDR10 certificate.
  int64_t targetVblankNs{0}; // Target from the same scheduler timing sample.
  int64_t preparedHeadMarginNs{0}; // Exact fast-path margin used by that sample.

  bool operator==(const EarlyVideoSelectionWindow&) const = default;
};

// An absolute owner deadline is meaningful only with the exact delivered media
// witness that established it. Observing this value never grants selection.
struct VideoSelectionDeadline
{
  EarlyVideoSelectionWindow witness;
  std::chrono::steady_clock::time_point deadline;
};

// A stable output command may originate from an earlier picture. It never
// grants current-frame selection or a native submission by itself.
[[nodiscard]] inline bool IsPresentationOutputCommandForPicture(
    const CurrentOutputAuthorizationCommand& command,
    const VideoPictureIdentity& picture,
    const RenderFrameHandle& handle)
{
  const auto& origin = command.authorization.identity;
  return command.IsTransportValid() &&
         command.authorization.owner == OutputAuthorizationOwner::PRESENTATION &&
         picture.IsPresentationAdmissible() && handle.HasGeneration() &&
         origin.epoch == picture.epoch && origin.timelineGeneration == picture.timelineGeneration &&
         origin.sequence <= picture.sequence &&
         (origin.sequence != picture.sequence || command.authorization.handle == handle);
}

struct StablePresentationOutputObservation
{
  CurrentOutputAuthorizationCommand command;
  // Only an exact receipt for the separately observed current frame.
  std::optional<QualifiedNativePresentationSubmissionObservation> nativeSubmission;
  // Exact independently qualified current target and renderer allocation.
  std::optional<PresentationTargetRealizationBinding> targetBinding;
};

struct VideoPresentationInfo
{
  bool valid{false};
  bool current{false};
  // RenderManager's exact scheduler decision for this frame. A valid retained
  // PRESENT_PAST snapshot may be used to finish already-admitted work, but it
  // is not interchangeable with the current frame or physical presentation.
  VideoPresentationEligibilityState presentationEligibility{
      VideoPresentationEligibilityState::PENDING_SCHEDULER_DECISION};
  VideoPresentationEligibilityReason presentationEligibilityReason{
      VideoPresentationEligibilityReason::AWAITING_SELECTION};
  VideoPictureIdentity identity;
  RenderFrameHandle handle;
  std::optional<VideoPresentationWorkTicket> workTicket{};
  // The immutable central Bob contract and the exact field selected by the
  // RenderManager scheduler step. Vulkan may produce the pair independently,
  // but output admission must consume this exact selected operation.
  VideoFieldProcessingRequirement fieldRequirement;
  std::optional<VideoFieldExecutionSample> selectedFieldSample;
  std::optional<VideoPresentationPermit> presentationPermit{};
  uint64_t sourcePacketSequence{0};
  // Provenance of this exact current primary picture; independent of the
  // latest codec state and of the graphics renderer's selected factory ID.
  VideoDecoderRoute decoderRoute{VideoDecoderRoute::UNKNOWN};
  // Player-owned exact snapshot of the streams which can be selected.
  std::optional<unsigned int> selectableVideoStreamCount;

  // This is a value snapshot composed from the exact presentation's source
  // members. PresentationFrame persists those members individually.
  QualifiedVideoSource source;
  VideoExecutionScanState executionScanState;
  // The actual float rate accepted by RenderManager, represented exactly as its binary rational
  // and qualified only for the source lifetime that configured it.
  std::optional<KODI::WINDOWING::ExactPositiveRational> configuredPresentationCadence;
  std::string stereoMode;

  VideoColorPolicyResult colorPolicy;
  QualifiedVideoResourceSet qualifiedResources;
  std::optional<VideoImportedRepresentationObservation> importedRepresentation;
  // Exact current-frame graph submission evidence, independent of colour
  // output authorization. This does not mean the frame was physically shown.
  std::optional<RendererGraphExecutionObservation> rendererGraphExecution;
  // Exact value evidence accepted for this PRESENT_CURRENT frame. It is
  // absent until the renderer result passes the existing identity, handle,
  // and renderer-lifetime checks.
  std::optional<RendererFrameRealizationResult> rendererExecution;

  // Qualified output remains a separate owner domain from renderer
  // execution and platform realization.
  std::optional<CurrentOutputAuthorizationCommand> qualifiedOutput;
  // Separate from exact-picture qualifiedOutput/presentedOutput reporting.
  // Physical readiness still belongs to the window-system owner.
  std::optional<StablePresentationOutputObservation> stablePresentationOutput;
  // Advisory wake boundary from an accepted ordinary compatibility scheduler
  // WAIT. It is neither a presentation permit nor a committed native hold.
  std::optional<std::chrono::steady_clock::time_point> compatibilitySelectionDeadline;
  // Static diagnostic reason only; never an authorization.
  const char* stablePresentationOutputRejection{"stable-output-no-current-command"};
  // Exact candidate execution route captured when this frame was admitted. A newer preparation
  // intent may advance the candidate scope while this already-admitted frame remains valid.
  std::optional<CandidateFrameExecutionAuthorization> candidateFrameExecutionAuthorization;
  std::optional<PresentationTargetUseCorrelation> targetUse;
  std::optional<PresentationTargetCoordinatorSnapshot> presentationTarget;
  std::optional<PresentationTargetRealizationParticipantObservation> targetRealization;
  std::optional<GuiCompositeParticipantSnapshot> guiComposite;
  std::optional<OutputSurfacePreparationProducerSnapshot> preparedSurface;
  std::optional<GuiCompositePreparationProducerSnapshot> preparedGui;
  std::optional<QualifiedNativePresentationSubmissionObservation> presentedOutput;
  std::optional<VideoRealizedOutputObservation> realizedOutput;

  // Geometry is renderer-owned and may be unavailable when no coherent
  // configured observation exists. It is deliberately not persisted in the
  // PresentationFrame.
  std::optional<VideoPresentationGeometry> geometry;
  // Exact frame/source/semantic geometry association captured in one
  // RenderManager state-lock observation.
  std::optional<VideoPresentationGeometryPublication> geometryPublication;
  VideoScaleState scale;

  RendererPresentationCapabilities rendererCapabilities;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return valid && identity.IsPresentationAdmissible() && handle.HasGeneration() &&
           (!workTicket || (workTicket->IsValid() && workTicket->source == identity &&
                            workTicket->handle == handle)) &&
           (!presentationPermit || (presentationPermit->IsValid() &&
                                    presentationPermit->source == identity &&
                                    presentationPermit->handle == handle)) &&
           (!candidateFrameExecutionAuthorization ||
            (candidateFrameExecutionAuthorization->IsValid() &&
             candidateFrameExecutionAuthorization->frameIdentity == identity &&
             candidateFrameExecutionAuthorization->frameHandle == handle));
  }

  [[nodiscard]] bool IsCurrent() const noexcept { return current && IsValid(); }
};

// Revocable, read-only geometry inputs for preparation of an exact queued
// source. The ticket binds slot/timeline/renderer/runtime/target/output-policy
// generations; geometry binds that source's own layout to the current semantic
// transform identity. This value grants no CURRENT or presentation authority.
struct VideoPresentationPreparationSnapshot
{
  VideoPresentationWorkTicket workTicket;
  VideoPresentationGeometryPublication geometry;
  // A queued Bob candidate is prepared against FIELD0, the first operation
  // authorized by its immutable source qualification. This grants no current
  // or presentation authority.
  std::optional<VideoFieldOutputOperationIdentity> fieldOutputOperation;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return workTicket.IsValid() && geometry.IsStructurallyValid() &&
           geometry.frame == workTicket.source && geometry.source.frame == workTicket.source &&
           (!fieldOutputOperation ||
            (fieldOutputOperation->IsValid() &&
             fieldOutputOperation->source == workTicket.source &&
             fieldOutputOperation->rendererExecutionGeneration ==
                 workTicket.rendererExecutionGeneration &&
             fieldOutputOperation->runtimeGeneration == workTicket.runtimeGeneration &&
             fieldOutputOperation->sample.identity.ordinal == 0));
  }
};

[[nodiscard]] inline bool IsCurrentNativePresentation(
    const QualifiedNativePresentationSubmissionObservation& observation,
    const VideoPictureIdentity& identity,
    const RenderFrameHandle& handle,
    uint64_t rendererExecutionGeneration,
    const CurrentOutputAuthorizationCommand& command)
{
  return observation.IsValid() && observation.identity.epoch == identity.epoch &&
         observation.identity.sequence == identity.sequence &&
         observation.identity.timelineGeneration == identity.timelineGeneration &&
         observation.handle == handle &&
         observation.rendererExecutionGeneration == rendererExecutionGeneration &&
         HasSameQualifiedOutputCommand(observation.outputCommand, command);
}

// Read-only join: the stable command must still describe the current picture's
// output policy. A receipt is optional before Flip and exact afterwards.
[[nodiscard]] inline std::optional<StablePresentationOutputObservation>
ObserveStablePresentationOutput(
    const VideoPresentationInfo& info,
    uint64_t rendererExecutionGeneration,
    const CurrentOutputAuthorizationCommand& command,
    const std::optional<QualifiedNativePresentationSubmissionObservation>& receipt,
    const PresentationTargetCoordinatorSnapshot* targetSnapshot = nullptr,
    const PresentationTargetRealizationParticipantObservation* participant = nullptr,
    const char** rejection = nullptr)
{
  const auto reject = [&](const char* reason) -> std::optional<StablePresentationOutputObservation>
  {
    if (rejection)
      *rejection = reason;
    return std::nullopt;
  };
  const auto& color = info.colorPolicy;
  if (!info.IsCurrent() || rendererExecutionGeneration == 0 ||
      !IsPresentationOutputCommandForPicture(command, info.identity, info.handle) ||
      (color.disposition != PolicyDisposition::SUPPORTED &&
       color.disposition != PolicyDisposition::SAFE_FALLBACK))
    return reject("stable-output-picture-or-command");
  VideoOutputPolicyContract policy{color.desiredOutput, color.rendererGeneration,
                                  color.displayGeneration, color.settingsGeneration,
                                  color.outputEnvironment};
  policy.execution = color.execution;
  policy.safeFallbackExecution = color.safeFallbackExecution;
  if (!HasSameQualifiedOutputPolicyContract(command.policy, policy))
    return reject("stable-output-policy-contract");

  // The output command may have been issued before the first target use was
  // authorized. Never synthesize or mutate that immutable command. Qualify the
  // current picture's target independently, using the coordinator and renderer.
  StablePresentationOutputObservation result{command, std::nullopt, std::nullopt};
  if (info.targetUse)
  {
    if (!targetSnapshot && info.presentationTarget)
      targetSnapshot = &*info.presentationTarget;
    if (!participant && info.targetRealization)
      participant = &*info.targetRealization;
    if (!info.targetUse->IsValid() || !targetSnapshot || !participant)
      return reject("stable-output-target-evidence-missing");
    if (QualifyPresentationTargetUse(*targetSnapshot, info.targetUse, *participant,
                                    rendererExecutionGeneration) !=
        PresentationTargetUseQualification::AUTHORIZED)
      return reject("stable-output-target-not-authorized");
    if (!participant->realization || !participant->realization->IsStructurallyValid() ||
        !participant->realizationIdentity ||
        *participant->realizationIdentity != participant->realization->binding.realizationIdentity)
      return reject("stable-output-realization-mismatch");
    if (command.authorization.targetUse && command.authorization.targetUse != info.targetUse)
      return reject("stable-output-command-target-conflict");
    result.targetBinding = participant->realization->binding;
  }
  if (receipt && IsCurrentNativePresentation(*receipt, info.identity, info.handle,
                                             rendererExecutionGeneration, command) &&
      receipt->outputCommand.authorization.targetUse == command.authorization.targetUse)
    result.nativeSubmission = receipt;
  if (rejection)
    *rejection = "stable-output-qualified";
  return result;
}

[[nodiscard]] inline bool IsCurrentGuiCompositeObservation(
    const GuiCompositeParticipantSnapshot& observation,
    const PresentationTargetUseCorrelation& targetUse)
{
  return observation.consumerUse && observation.consumerUse->target == targetUse;
}

[[nodiscard]] inline bool IsCurrentTargetRealizationObservation(
    const PresentationTargetRealizationParticipantObservation& observation,
    const PresentationTargetUseCorrelation& targetUse,
    uint64_t rendererExecutionGeneration)
{
  return observation.IsParticipating() && observation.current &&
         observation.rendererExecutionGeneration == rendererExecutionGeneration &&
         observation.realization && observation.realization->IsStructurallyValid() &&
         observation.realization->binding.targetGeneration == targetUse.targetGeneration &&
         observation.realization->binding.targetIdentity == targetUse.targetIdentity;
}

} // namespace KODI::VIDEO
