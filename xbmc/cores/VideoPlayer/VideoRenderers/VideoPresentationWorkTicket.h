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
#include <memory>
#include <optional>
#include <utility>

class CRenderManager;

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
  SCHEDULER_RETAINED_OUTPUT_PENDING,
};

//! Native acquired-image identity, not a retained output-pool publication.
//! The acquisition serial distinguishes successive uses of the same swapchain image.
struct VideoPresentationDirectOutputIdentity
{
  uint64_t surfaceGeneration{};
  uint64_t swapchainGeneration{};
  uint32_t imageIndex{};
  uint64_t imageGeneration{};
  uint64_t acquireSerial{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return surfaceGeneration && swapchainGeneration && imageGeneration && acquireSerial;
  }
  bool operator==(const VideoPresentationDirectOutputIdentity&) const = default;
};

[[nodiscard]] constexpr bool IsSchedulerRetainedPresentationReason(
    VideoPresentationEligibilityReason reason) noexcept
{
  return reason == VideoPresentationEligibilityReason::SCHEDULER_RETAINED_NEAR_DUE ||
         reason == VideoPresentationEligibilityReason::SCHEDULER_RETAINED_OUTPUT_PENDING;
}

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
  // Exact completed GPU publication fence value. Zero is permitted for older/non-GPU fixtures,
  // but a transaction retention lease requires this identity to be present.
  uint64_t completionTimelineValue{};
  uint64_t outputTransformGeneration{};
  std::optional<VideoPresentationDirectOutputIdentity> directOutput{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    const bool storageValid = directOutput
        ? directOutput->IsValid() && !publicationGeneration && !poolGeneration && !slot &&
              !slotGeneration && directOutput->imageGeneration == imageGeneration &&
              !fieldOutputOperation && completionTimelineValue && outputTransformGeneration
        : publicationGeneration != 0 && poolGeneration != 0 && slotGeneration != 0;
    return workTicketIdentity.IsValid() && source.IsPresentationAdmissible() && storageValid &&
           targetGeneration != 0 && imageGeneration != 0 && executionContextGeneration != 0 &&
           runtimeOwnerIdentity != 0 && runtimeGeneration != 0 &&
           (!fieldOutputOperation ||
            (fieldOutputOperation->IsValid() && fieldOutputOperation->source == source &&
             fieldOutputOperation->runtimeGeneration == runtimeGeneration));
  }

  bool operator==(const VideoPresentationOutputIdentity&) const = default;
};

struct VideoPresentationOutputRetentionLeaseIdentity
{
  uint64_t authorityGeneration{};
  uint64_t value{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return authorityGeneration != 0 && value != 0;
  }

  bool operator==(const VideoPresentationOutputRetentionLeaseIdentity&) const = default;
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

enum class VideoPresentationOutputRetentionLeaseState
{
  AVAILABLE,
  PERMIT_RESERVED,
  ISSUE_IN_PROGRESS,
  SUBMITTED,
  UNCERTAIN_SUBMISSION,
  CONSUMED,
};

//! Exact RenderManager-issued authorization retention for one already-qualified candidate
//! output. It does not publish pixels or grant a native issue; the Vulkan output's own target
//! lease remains responsible for GPU resource lifetime.
struct VideoPresentationOutputRetentionLeaseToken
{
  VideoPresentationOutputRetentionLeaseIdentity identity;
  VideoPresentationWorkTicket workTicket;
  VideoPresentationOutputIdentity output;
  VideoPresentationOutputRetentionLeaseState state{
      VideoPresentationOutputRetentionLeaseState::AVAILABLE};
  VideoPresentationPermitIdentity boundPermit;
};

class VideoPresentationOutputRetentionLease
{
public:
  [[nodiscard]] bool IsValid() const noexcept
  {
    return m_token && m_token->identity.IsValid() && m_token->workTicket.IsValid() &&
           m_token->output.IsValid() &&
           m_token->output.workTicketIdentity == m_token->workTicket.identity &&
           m_token->output.source == m_token->workTicket.source &&
           m_token->output.completionTimelineValue != 0 &&
           m_token->output.outputTransformGeneration != 0;
  }
  [[nodiscard]] VideoPresentationOutputRetentionLeaseIdentity Identity() const noexcept
  {
    return m_token ? m_token->identity : VideoPresentationOutputRetentionLeaseIdentity{};
  }
  [[nodiscard]] const VideoPresentationWorkTicket* WorkTicket() const noexcept
  {
    return m_token ? &m_token->workTicket : nullptr;
  }
  [[nodiscard]] const VideoPresentationOutputIdentity* Output() const noexcept
  {
    return m_token ? &m_token->output : nullptr;
  }
  bool operator==(const VideoPresentationOutputRetentionLease& other) const noexcept
  {
    return m_token == other.m_token;
  }

private:
  friend class ::CRenderManager;
  explicit VideoPresentationOutputRetentionLease(
      std::shared_ptr<VideoPresentationOutputRetentionLeaseToken> token)
    : m_token(std::move(token))
  {
  }

  std::shared_ptr<VideoPresentationOutputRetentionLeaseToken> m_token;
};

struct VideoPresentationCandidateInputRetentionLeaseIdentity
{
  uint64_t authorityGeneration{};
  uint64_t value{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return authorityGeneration != 0 && value != 0;
  }

  bool operator==(const VideoPresentationCandidateInputRetentionLeaseIdentity&) const = default;
};

// Keeps the exact RenderManager-owned source slot alive while a qualified VIDEO_GUI candidate
// finishes producer/composition work. It carries no scheduler or presentation authority; the
// candidate authorization and the normal output permit remain independently validated.
struct VideoPresentationCandidateInputRetentionLeaseToken
{
  VideoPresentationCandidateInputRetentionLeaseIdentity identity;
  VideoPresentationWorkTicket workTicket;
};

class VideoPresentationCandidateInputRetentionLease
{
public:
  [[nodiscard]] bool IsValid() const noexcept
  {
    return m_token && m_token->identity.IsValid() && m_token->workTicket.IsValid();
  }
  [[nodiscard]] VideoPresentationCandidateInputRetentionLeaseIdentity Identity() const noexcept
  {
    return m_token ? m_token->identity : VideoPresentationCandidateInputRetentionLeaseIdentity{};
  }
  [[nodiscard]] const VideoPresentationWorkTicket* WorkTicket() const noexcept
  {
    return m_token ? &m_token->workTicket : nullptr;
  }
  bool operator==(const VideoPresentationCandidateInputRetentionLease& other) const noexcept
  {
    return m_token == other.m_token;
  }

private:
  friend class ::CRenderManager;
  explicit VideoPresentationCandidateInputRetentionLease(
      std::shared_ptr<VideoPresentationCandidateInputRetentionLeaseToken> token)
    : m_token(std::move(token))
  {
  }

  std::shared_ptr<VideoPresentationCandidateInputRetentionLeaseToken> m_token;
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

// A one-shot live permission for one completed, source-bearing output publication. The work ticket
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
  std::optional<VideoPresentationOutputRetentionLeaseIdentity> outputRetentionLeaseIdentity;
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
           (!outputRetentionLeaseIdentity ||
            (!output.directOutput && outputRetentionLeaseIdentity->IsValid() &&
             outputRetentionLeaseIdentity->authorityGeneration ==
                 workTicket.identity.authorityGeneration &&
             output.completionTimelineValue != 0 &&
             output.outputTransformGeneration != 0)) &&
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
  //! SDR reserves only when its exact completed source is ready for native issue.
  std::optional<VideoPresentationPermit> (*reserveIssue)(
      void*, const VideoPresentationWorkTicket&, const VideoPresentationOutputIdentity&,
      uint64_t){};
};

} // namespace KODI::VIDEO
