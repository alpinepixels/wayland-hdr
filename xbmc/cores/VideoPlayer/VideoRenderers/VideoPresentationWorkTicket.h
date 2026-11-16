/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "RenderFrameHandle.h"
#include "cores/VideoPlayer/PresentationTargetIdentity.h"
#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoFieldProcessingRequirement.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO
{
struct VideoPresentationWorkTicketIdentity
{
  uint64_t authorityGeneration{};
  uint64_t value{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return authorityGeneration != 0 && value != 0;
  }

  bool operator==(const VideoPresentationWorkTicketIdentity&) const = default;
};

enum class VideoPresentationWorkTicketState
{
  UNKNOWN,
  ISSUED,
  VALID,
  REVOKED,
  TERMINAL,
};

// RenderManager's scheduling decision for the exact work item is distinct from
// ticket/resource lifetime and from the one-shot native presentation permit.
enum class VideoPresentationEligibilityState
{
  PENDING_SCHEDULER_DECISION,
  ELIGIBLE,
  PERMANENTLY_INELIGIBLE,
};

enum class VideoPresentationEligibilityReason
{
  NONE,
  AWAITING_SELECTION,
  SCHEDULER_RETAINED_NEAR_DUE,
  SCHEDULER_CURRENT,
  SCHEDULER_DROPPED,
  WORK_REVOKED,
  WORK_TERMINAL,
  TIMELINE_INVALIDATED,
  OUTPUT_MISMATCH,
  OUTPUT_FRONTIER_REJECTED,
};

struct VideoPresentationOutputIdentity
{
  VideoPresentationWorkTicketIdentity workTicketIdentity;
  VideoPictureIdentity source;
  uint64_t publicationGeneration{};
  uint64_t poolGeneration{};
  uint64_t slot{};
  uint64_t slotGeneration{};
  uint64_t targetGeneration{};
  uint64_t imageGeneration{};
  uint64_t executionContextGeneration{};
  uint64_t runtimeOwnerIdentity{};
  uint64_t runtimeGeneration{};
  std::optional<VideoFieldOutputOperationIdentity> fieldOutputOperation;

  [[nodiscard]] bool IsValid() const noexcept
  {
    return workTicketIdentity.IsValid() && source.IsPresentationAdmissible() &&
           publicationGeneration != 0 && poolGeneration != 0 && slotGeneration != 0 &&
           targetGeneration != 0 && imageGeneration != 0 && executionContextGeneration != 0 &&
           runtimeOwnerIdentity != 0 && runtimeGeneration != 0 &&
           (!fieldOutputOperation ||
            (fieldOutputOperation->IsValid() && fieldOutputOperation->source == source &&
             fieldOutputOperation->runtimeGeneration == runtimeGeneration));
  }

  bool operator==(const VideoPresentationOutputIdentity&) const = default;
};

struct VideoPresentationPermitIdentity
{
  uint64_t authorityGeneration{};
  uint64_t value{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return authorityGeneration != 0 && value != 0;
  }

  bool operator==(const VideoPresentationPermitIdentity&) const = default;
};

enum class VideoPresentationPermitState
{
  UNKNOWN,
  UNISSUED,
  RESERVED,
  ISSUING,
  SUBMITTED,
  DISCARDED,
  CANCELLED,
  REVOKED,
  DEFINITIVELY_NOT_SUBMITTED,
  UNCERTAIN_SUBMISSION,
  TERMINAL,
};

enum class VideoPresentationFeedbackOutcome
{
  PRESENTED,
  DISCARDED,
};

// Immutable-by-convention, pointer-free provenance for one RenderManager-admitted
// video execution. It authorizes neither presentation nor physical activation.
struct VideoPresentationWorkTicket
{
  VideoPresentationWorkTicketIdentity identity;
  VideoPictureIdentity source;
  ::RenderFrameHandle handle;
  uint64_t timelineGeneration{};
  uint64_t schedulerLifecycleGeneration{};
  uint64_t rendererLifecycleGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t runtimeOwnerIdentity{};
  uint64_t runtimeGeneration{};
  uint64_t executionContextGeneration{};
  uint64_t presentationTargetGeneration{};
  PresentationTargetIdentity presentationTargetIdentity;
  uint64_t outputPolicyAuthorityIdentity{};
  uint64_t outputPolicyGeneration{};
  uint64_t rendererPolicyGeneration{};
  uint64_t displayPolicyGeneration{};
  uint64_t settingsPolicyGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return identity.IsValid() && source.IsPresentationAdmissible() && handle.HasGeneration() &&
           timelineGeneration != 0 && source.timelineGeneration == timelineGeneration &&
           schedulerLifecycleGeneration != 0 && rendererLifecycleGeneration != 0 &&
           rendererExecutionGeneration != 0 && runtimeOwnerIdentity != 0 &&
           runtimeGeneration != 0 && executionContextGeneration != 0 &&
           presentationTargetGeneration != 0 && presentationTargetIdentity.IsValid() &&
           outputPolicyAuthorityIdentity != 0 &&
           outputPolicyGeneration != 0 && rendererPolicyGeneration != 0 &&
           displayPolicyGeneration != 0 && settingsPolicyGeneration != 0;
  }

  bool operator==(const VideoPresentationWorkTicket&) const = default;
};

// A disposition is only an answer about the scheduler's opportunity for this
// exact completed transaction. It conveys no permit, native issue, PRESENTED,
// or resource-release authority.
struct VideoPresentationOutputDisposition
{
  VideoPresentationEligibilityState state{
      VideoPresentationEligibilityState::PERMANENTLY_INELIGIBLE};
  VideoPresentationEligibilityReason reason{VideoPresentationEligibilityReason::WORK_TERMINAL};
  VideoPresentationWorkTicket workTicket;
  VideoPresentationOutputIdentity output;

  [[nodiscard]] bool IsFor(const VideoPresentationWorkTicket& ticket,
                           const VideoPresentationOutputIdentity& identity) const noexcept
  {
    return workTicket == ticket && output == identity;
  }

  bool operator==(const VideoPresentationOutputDisposition&) const = default;
};

enum class VideoPresentationIssueResult
{
  ACCEPTED,
  DEFINITIVELY_NOT_SUBMITTED,
  UNCERTAIN,
};

struct VideoPresentationNativeAttemptIdentity
{
  uint64_t executionContextGeneration{};
  uint64_t surfaceGeneration{};
  uint64_t swapchainGeneration{};
  uint64_t imageGeneration{};
  uint64_t serial{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return executionContextGeneration != 0 && surfaceGeneration != 0 &&
           swapchainGeneration != 0 && imageGeneration != 0 && serial != 0;
  }

  bool operator==(const VideoPresentationNativeAttemptIdentity&) const = default;
};

// A one-shot live permission for one completed, source-bearing PQ publication. The work ticket
// remains immutable provenance; this separate value can be revoked/reserved/consumed by the
// RenderManager without changing that provenance.
struct VideoPresentationPermit
{
  VideoPresentationPermitIdentity identity;
  VideoPresentationWorkTicket workTicket;
  VideoPresentationWorkTicketIdentity workTicketIdentity;
  VideoPictureIdentity source;
  ::RenderFrameHandle handle;
  uint64_t timelineGeneration{};
  uint64_t schedulerLifecycleGeneration{};
  uint64_t workTicketAuthorityGeneration{};
  uint64_t rendererLifecycleGeneration{};
  uint64_t rendererExecutionGeneration{};
  uint64_t runtimeOwnerIdentity{};
  uint64_t runtimeGeneration{};
  uint64_t executionContextGeneration{};
  uint64_t presentationTargetGeneration{};
  PresentationTargetIdentity presentationTargetIdentity;
  VideoPresentationOutputIdentity output;
  uint64_t feedbackId{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return identity.IsValid() && workTicket.IsValid() &&
           workTicketIdentity.IsValid() && workTicket.identity == workTicketIdentity &&
           source.IsPresentationAdmissible() && handle.HasGeneration() &&
           timelineGeneration != 0 && source.timelineGeneration == timelineGeneration &&
           schedulerLifecycleGeneration != 0 && workTicketAuthorityGeneration != 0 &&
           rendererLifecycleGeneration != 0 && rendererExecutionGeneration != 0 &&
           runtimeOwnerIdentity != 0 && runtimeGeneration != 0 && executionContextGeneration != 0 &&
           presentationTargetGeneration != 0 && presentationTargetIdentity.IsValid() &&
           output.IsValid() && output.runtimeOwnerIdentity == runtimeOwnerIdentity &&
           output.workTicketIdentity == workTicketIdentity && output.source == source &&
           output.runtimeGeneration == runtimeGeneration &&
           output.executionContextGeneration == executionContextGeneration &&
           (!output.fieldOutputOperation ||
            (output.fieldOutputOperation->source == source &&
             output.fieldOutputOperation->runtimeGeneration == runtimeGeneration &&
             output.fieldOutputOperation->rendererExecutionGeneration ==
                 rendererExecutionGeneration)) &&
           workTicket.source == source && workTicket.handle == handle &&
           workTicket.timelineGeneration == timelineGeneration &&
           workTicket.schedulerLifecycleGeneration == schedulerLifecycleGeneration &&
           workTicket.rendererLifecycleGeneration == rendererLifecycleGeneration &&
           workTicket.rendererExecutionGeneration == rendererExecutionGeneration &&
           workTicket.runtimeOwnerIdentity == runtimeOwnerIdentity &&
           workTicket.runtimeGeneration == runtimeGeneration &&
           workTicket.executionContextGeneration == executionContextGeneration &&
           workTicket.presentationTargetGeneration == presentationTargetGeneration &&
           workTicket.presentationTargetIdentity == presentationTargetIdentity && feedbackId != 0;
  }

  bool operator==(const VideoPresentationPermit&) const = default;
};

struct VideoPresentationPermitCallbacks
{
  void* context{};
  bool (*beginIssue)(void*, const VideoPresentationPermit&) noexcept{};
  void (*finishIssue)(void*, const VideoPresentationPermit&,
                      VideoPresentationIssueResult,
                      const VideoPresentationNativeAttemptIdentity&) noexcept{};
  //! Non-mutating revalidation while a WSI acquire is pending, before GPU copy submission.
  bool (*validateIssue)(void*, const VideoPresentationPermit&) noexcept{};
  //! Terminally cancel only a still-reserved permit when its pending acquire becomes stale.
  void (*cancelIssue)(void*, const VideoPresentationPermit&) noexcept{};
  //! Diagnostic join key only. Never read by authority or issue decisions.
  uint64_t diagnosticWsiDecisionIdentity{};
  //! Snapshot of the already-computed caller PQ readiness enum; diagnostic only.
  uint16_t diagnosticPqReadiness{};
};

} // namespace KODI::VIDEO
