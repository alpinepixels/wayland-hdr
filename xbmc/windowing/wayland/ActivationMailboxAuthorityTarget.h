/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoAuthorityRevocation.h"
#include "cores/VideoPlayer/VideoOutputImageDescriptionPreparation.h"

#include <cstdint>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <unordered_map>

namespace KODI::WINDOWING::WAYLAND
{

enum class WaylandActivationMailboxOperation
{
  SURFACE_CURRENT,
  IMAGE_DESCRIPTION_CURRENT,
};

enum class WaylandActivationMailboxStatus
{
  ACCEPTED,
  STALE,
  REVOKED,
  INVALID,
  FAILED,
};

struct WaylandActivationMailboxRequest
{
  KODI::VIDEO::VideoAuthorityRevocationTarget target{
      KODI::VIDEO::VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX};
  WaylandActivationMailboxOperation operation{WaylandActivationMailboxOperation::SURFACE_CURRENT};

  uint64_t mailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  uint64_t preparedResourceGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    if (mailboxRequestGeneration == 0 || surfaceLifetimeToken == 0 ||
        outputLifetimeGeneration == 0 || bindingGeneration == 0 || !authorization.IsValid())
      return false;

    if (target == KODI::VIDEO::VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX)
    {
      return operation == WaylandActivationMailboxOperation::SURFACE_CURRENT &&
             preparedResourceGeneration == 0;
    }

    if (target ==
        KODI::VIDEO::VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
    {
      return operation == WaylandActivationMailboxOperation::IMAGE_DESCRIPTION_CURRENT &&
             preparedResourceGeneration != 0;
    }

    return false;
  }
};

struct WaylandActivationMailboxQualification
{
  uint64_t mailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  uint64_t preparedResourceGeneration{0};
  bool revoked{false};

  [[nodiscard]] bool IsValidFor(KODI::VIDEO::VideoAuthorityRevocationTarget target) const
  {
    if (mailboxRequestGeneration == 0 || surfaceLifetimeToken == 0 ||
        outputLifetimeGeneration == 0 || bindingGeneration == 0 || !authorization.IsValid())
      return false;

    if (target == KODI::VIDEO::VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX)
      return preparedResourceGeneration == 0;

    if (target ==
        KODI::VIDEO::VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
      return preparedResourceGeneration != 0;

    return false;
  }
};

struct WaylandActivationMailboxResult
{
  KODI::VIDEO::VideoAuthorityRevocationTarget target{
      KODI::VIDEO::VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX};
  uint64_t mailboxRequestGeneration{0};
  WaylandActivationMailboxStatus status{WaylandActivationMailboxStatus::INVALID};
  KODI::VIDEO::VideoAuthorityTargetObligation obligation{
      KODI::VIDEO::VideoAuthorityTargetObligation::NONE};

  [[nodiscard]] bool IsValid() const
  {
    if (mailboxRequestGeneration == 0)
      return false;
    if (target != KODI::VIDEO::VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX &&
        target !=
            KODI::VIDEO::VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
      return false;
    return obligation == KODI::VIDEO::VideoAuthorityTargetObligation::NONE;
  }
};

[[nodiscard]] inline bool SameActivationAuthorization(
    const KODI::VIDEO::OutputPresentationAuthorization& left,
    const KODI::VIDEO::OutputPresentationAuthorization& right)
{
  return left.owner == right.owner && left.identity.epoch == right.identity.epoch &&
         left.identity.sequence == right.identity.sequence &&
         left.identity.timelineGeneration == right.identity.timelineGeneration &&
         left.handle == right.handle && left.rendererGeneration == right.rendererGeneration &&
         left.displayGeneration == right.displayGeneration &&
         left.settingsGeneration == right.settingsGeneration;
}

[[nodiscard]] inline WaylandActivationMailboxResult ValidateActivationMailboxRequest(
    const WaylandActivationMailboxRequest& request,
    const WaylandActivationMailboxQualification& current)
{
  WaylandActivationMailboxResult result{request.target, request.mailboxRequestGeneration,
                                        WaylandActivationMailboxStatus::INVALID,
                                        KODI::VIDEO::VideoAuthorityTargetObligation::NONE};

  if (!request.IsValid() || !current.IsValidFor(request.target))
    return result;

  if (current.revoked)
  {
    result.status = WaylandActivationMailboxStatus::REVOKED;
    return result;
  }

  if (request.mailboxRequestGeneration != current.mailboxRequestGeneration ||
      request.surfaceLifetimeToken != current.surfaceLifetimeToken ||
      request.outputLifetimeGeneration != current.outputLifetimeGeneration ||
      request.bindingGeneration != current.bindingGeneration ||
      !SameActivationAuthorization(request.authorization, current.authorization) ||
      request.preparedResourceGeneration != current.preparedResourceGeneration)
  {
    result.status = WaylandActivationMailboxStatus::STALE;
    return result;
  }

  result.status = WaylandActivationMailboxStatus::ACCEPTED;
  return result;
}


enum class WaylandActivationReceiverStatus
{
  READY,
  REVOKED,
  STALE,
  INVALID,
};

struct WaylandActivationReceiverQualification
{
  uint64_t surfaceMailboxRequestGeneration{0};
  uint64_t imageDescriptionMailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  uint64_t preparedResourceGeneration{0};
  bool revoked{false};

  [[nodiscard]] bool IsValid() const
  {
    return surfaceMailboxRequestGeneration != 0 &&
           imageDescriptionMailboxRequestGeneration != 0 && surfaceLifetimeToken != 0 &&
           outputLifetimeGeneration != 0 && bindingGeneration != 0 && authorization.IsValid() &&
           preparedResourceGeneration != 0;
  }
};

// Fresh authority facts that remain meaningful after the preparation owner has transferred the
// physical image-description lifetime. The promoted physical generation is deliberately absent:
// its sole authoritative source is then the active-output transaction coordinator.
struct WaylandActivationReceiverLogicalQualification
{
  uint64_t surfaceMailboxRequestGeneration{0};
  uint64_t imageDescriptionMailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  bool revoked{false};

  [[nodiscard]] bool IsValid() const
  {
    return surfaceMailboxRequestGeneration != 0 && imageDescriptionMailboxRequestGeneration != 0 &&
           surfaceLifetimeToken != 0 && outputLifetimeGeneration != 0 && bindingGeneration != 0 &&
           authorization.IsValid();
  }
};

[[nodiscard]] inline WaylandActivationReceiverStatus ValidateActivationReceiver(
    const WaylandActivationMailboxRequest& surfaceRequest,
    const WaylandActivationMailboxRequest& imageDescriptionRequest,
    const WaylandActivationReceiverQualification& current)
{
  using KODI::VIDEO::VideoAuthorityRevocationTarget;

  if (!surfaceRequest.IsValid() || !imageDescriptionRequest.IsValid() || !current.IsValid())
    return WaylandActivationReceiverStatus::INVALID;

  if (surfaceRequest.target != VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX ||
      surfaceRequest.operation != WaylandActivationMailboxOperation::SURFACE_CURRENT ||
      imageDescriptionRequest.target !=
          VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX ||
      imageDescriptionRequest.operation !=
          WaylandActivationMailboxOperation::IMAGE_DESCRIPTION_CURRENT)
  {
    return WaylandActivationReceiverStatus::INVALID;
  }

  if (current.revoked)
    return WaylandActivationReceiverStatus::REVOKED;

  if (surfaceRequest.mailboxRequestGeneration != current.surfaceMailboxRequestGeneration ||
      imageDescriptionRequest.mailboxRequestGeneration !=
          current.imageDescriptionMailboxRequestGeneration ||
      surfaceRequest.surfaceLifetimeToken != current.surfaceLifetimeToken ||
      imageDescriptionRequest.surfaceLifetimeToken != current.surfaceLifetimeToken ||
      surfaceRequest.outputLifetimeGeneration != current.outputLifetimeGeneration ||
      imageDescriptionRequest.outputLifetimeGeneration != current.outputLifetimeGeneration ||
      surfaceRequest.bindingGeneration != current.bindingGeneration ||
      imageDescriptionRequest.bindingGeneration != current.bindingGeneration ||
      !SameActivationAuthorization(surfaceRequest.authorization, current.authorization) ||
      !SameActivationAuthorization(imageDescriptionRequest.authorization, current.authorization) ||
      !SameActivationAuthorization(surfaceRequest.authorization,
                                   imageDescriptionRequest.authorization) ||
      surfaceRequest.preparedResourceGeneration != 0 ||
      imageDescriptionRequest.preparedResourceGeneration != current.preparedResourceGeneration)
  {
    return WaylandActivationReceiverStatus::STALE;
  }

  return WaylandActivationReceiverStatus::READY;
}

enum class WaylandActivationMutationTicketState
{
  CLAIMED,
  MUTATION_BEGUN,
  COMPLETE,
};

enum class WaylandActivationMutationOperation
{
  CANDIDATE_ACTIVATION,
  HDR_LKG_RESTORATION,
  SDR_UNSET_RESTORATION,
  // A normal SDR authority change. It is deliberately distinct from restoring an already
  // authoritative SDR state and from HDR candidate activation.
  SDR_UNSET_TRANSITION,
};

enum class WaylandActivationMutationOutcome
{
  CLAIMED,
  MUTATION_BEGUN,
  ABORTED_BEFORE_MUTATION,
  PHYSICALLY_COMPLETED_NON_AUTHORITATIVE,
  AUTHORITATIVE_SUCCESS,
  RESTORATION_SUCCEEDED,
  // Physical evidence only. The active-output coordinator remains responsible for the later
  // logical SDR commit, so this result must never be interpreted as ACTIVE_SDR installation.
  SDR_TRANSITION_PHYSICAL_SUCCESS,
  MUTATION_FAILED,
  DUPLICATE,
  STALE,
  INVALID,
};

struct WaylandActivationMutationTicketResult
{
  uint64_t ticketId{0};
  WaylandActivationMutationOutcome outcome{WaylandActivationMutationOutcome::INVALID};
};

struct WaylandActivationMutationTicketSnapshot
{
  uint64_t ticketId{0};
  WaylandActivationReceiverQualification qualification;
  WaylandActivationMutationTicketState state{WaylandActivationMutationTicketState::CLAIMED};
  bool revoked{false};
  std::optional<WaylandActivationMutationOutcome> terminalOutcome;
  WaylandActivationMutationOperation operation{
      WaylandActivationMutationOperation::CANDIDATE_ACTIVATION};
};

// Operation identity only. This tracker does not mint or replace presentation authority.
// Every ticket copies the already-qualified Phase 6 authorization tuple and the independent
// mailbox/resource/lifetime generations. Native work must execute outside this object's mutex.
class CWaylandActivationMutationTicketTracker
{
public:
  [[nodiscard]] WaylandActivationMutationTicketResult Claim(
      const WaylandActivationReceiverQualification& qualification)
  {
    if (!qualification.IsValid() || qualification.revoked)
      return {};

    std::scoped_lock lock(m_mutex);
    if (m_lastTicketId == std::numeric_limits<uint64_t>::max())
      return {};

    for (auto& [id, record] : m_tickets)
    {
      if (record.state != WaylandActivationMutationTicketState::COMPLETE)
        record.revoked = true;
    }

    const uint64_t ticketId = ++m_lastTicketId;
    Record record;
    record.ticketId = ticketId;
    record.qualification = qualification;
    record.operation = WaylandActivationMutationOperation::CANDIDATE_ACTIVATION;
    m_tickets.emplace(ticketId, record);
    m_currentTicketId = ticketId;
    return {ticketId, WaylandActivationMutationOutcome::CLAIMED};
  }

  // Non-candidate output mutations keep exact authority in their coordinator lease. The ticket is
  // only the existing mutation lifecycle gate, so SDR never needs fake HDR mailbox/resource data.
  [[nodiscard]] WaylandActivationMutationTicketResult ClaimOutputMutation(
      WaylandActivationMutationOperation operation)
  {
    if (operation == WaylandActivationMutationOperation::CANDIDATE_ACTIVATION)
      return {};

    std::scoped_lock lock(m_mutex);
    if (m_lastTicketId == std::numeric_limits<uint64_t>::max())
      return {};
    for (auto& [id, record] : m_tickets)
    {
      if (record.state != WaylandActivationMutationTicketState::COMPLETE)
        record.revoked = true;
    }
    const uint64_t ticketId = ++m_lastTicketId;
    Record record;
    record.ticketId = ticketId;
    record.operation = operation;
    m_tickets.emplace(ticketId, record);
    m_currentTicketId = ticketId;
    return {ticketId, WaylandActivationMutationOutcome::CLAIMED};
  }

  [[nodiscard]] WaylandActivationMutationTicketResult ClaimRestoration(
      WaylandActivationMutationOperation operation)
  {
    if (operation != WaylandActivationMutationOperation::HDR_LKG_RESTORATION &&
        operation != WaylandActivationMutationOperation::SDR_UNSET_RESTORATION)
      return {};
    return ClaimOutputMutation(operation);
  }

  void Revoke()
  {
    std::scoped_lock lock(m_mutex);
    for (auto& [id, record] : m_tickets)
    {
      if (record.state != WaylandActivationMutationTicketState::COMPLETE)
        record.revoked = true;
    }
    m_currentTicketId = 0;
  }

  [[nodiscard]] WaylandActivationMutationTicketResult BeginMutation(uint64_t ticketId)
  {
    std::scoped_lock lock(m_mutex);
    const auto it = m_tickets.find(ticketId);
    if (it == m_tickets.end())
      return {ticketId, WaylandActivationMutationOutcome::STALE};

    auto& record = it->second;
    if (record.state == WaylandActivationMutationTicketState::COMPLETE ||
        record.state == WaylandActivationMutationTicketState::MUTATION_BEGUN)
      return {ticketId, WaylandActivationMutationOutcome::DUPLICATE};

    if (record.revoked || m_currentTicketId != ticketId)
    {
      record.state = WaylandActivationMutationTicketState::COMPLETE;
      record.terminalOutcome = WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION;
      if (m_currentTicketId == ticketId)
        m_currentTicketId = 0;
      return {ticketId, *record.terminalOutcome};
    }

    record.state = WaylandActivationMutationTicketState::MUTATION_BEGUN;
    return {ticketId, WaylandActivationMutationOutcome::MUTATION_BEGUN};
  }

  [[nodiscard]] WaylandActivationMutationTicketResult Complete(uint64_t ticketId,
                                                                bool nativeSucceeded)
  {
    std::scoped_lock lock(m_mutex);
    const auto it = m_tickets.find(ticketId);
    if (it == m_tickets.end())
      return {ticketId, WaylandActivationMutationOutcome::STALE};

    auto& record = it->second;
    if (record.state == WaylandActivationMutationTicketState::COMPLETE)
      return {ticketId, WaylandActivationMutationOutcome::DUPLICATE};
    if (record.state != WaylandActivationMutationTicketState::MUTATION_BEGUN)
      return {ticketId, WaylandActivationMutationOutcome::STALE};

    record.state = WaylandActivationMutationTicketState::COMPLETE;
    if (!nativeSucceeded)
      record.terminalOutcome = WaylandActivationMutationOutcome::MUTATION_FAILED;
    else if (record.revoked || m_currentTicketId != ticketId)
      record.terminalOutcome =
          WaylandActivationMutationOutcome::PHYSICALLY_COMPLETED_NON_AUTHORITATIVE;
    else
      switch (record.operation)
      {
        case WaylandActivationMutationOperation::CANDIDATE_ACTIVATION:
          record.terminalOutcome = WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS;
          break;
        case WaylandActivationMutationOperation::HDR_LKG_RESTORATION:
        case WaylandActivationMutationOperation::SDR_UNSET_RESTORATION:
          record.terminalOutcome = WaylandActivationMutationOutcome::RESTORATION_SUCCEEDED;
          break;
        case WaylandActivationMutationOperation::SDR_UNSET_TRANSITION:
          record.terminalOutcome =
              WaylandActivationMutationOutcome::SDR_TRANSITION_PHYSICAL_SUCCESS;
          break;
      }

    if (m_currentTicketId == ticketId)
      m_currentTicketId = 0;
    return {ticketId, *record.terminalOutcome};
  }

  // BeginMutation reserves the existing ticket lifecycle immediately before a native call. A
  // coordinator revocation may still win in the tiny interval after that reservation and before
  // the call itself. Record that exact case as pre-mutation abort rather than pretending a
  // physical mutation failed or completed.
  [[nodiscard]] WaylandActivationMutationTicketResult AbortBeforeNative(uint64_t ticketId)
  {
    std::scoped_lock lock(m_mutex);
    const auto it = m_tickets.find(ticketId);
    if (it == m_tickets.end())
      return {ticketId, WaylandActivationMutationOutcome::STALE};

    auto& record = it->second;
    if (record.state == WaylandActivationMutationTicketState::COMPLETE)
      return {ticketId, WaylandActivationMutationOutcome::DUPLICATE};
    if (record.operation == WaylandActivationMutationOperation::CANDIDATE_ACTIVATION ||
        record.state != WaylandActivationMutationTicketState::MUTATION_BEGUN)
      return {ticketId, WaylandActivationMutationOutcome::STALE};

    record.state = WaylandActivationMutationTicketState::COMPLETE;
    record.terminalOutcome = WaylandActivationMutationOutcome::ABORTED_BEFORE_MUTATION;
    if (m_currentTicketId == ticketId)
      m_currentTicketId = 0;
    return {ticketId, *record.terminalOutcome};
  }

  [[nodiscard]] std::optional<WaylandActivationMutationTicketSnapshot> GetSnapshot(
      uint64_t ticketId) const
  {
    std::scoped_lock lock(m_mutex);
    const auto it = m_tickets.find(ticketId);
    if (it == m_tickets.end())
      return std::nullopt;
    const auto& record = it->second;
    return WaylandActivationMutationTicketSnapshot{record.ticketId, record.qualification,
                                                   record.state, record.revoked,
                                                   record.terminalOutcome, record.operation};
  }

  [[nodiscard]] bool ForgetCompleted(uint64_t ticketId)
  {
    std::scoped_lock lock(m_mutex);
    const auto it = m_tickets.find(ticketId);
    if (it == m_tickets.end() ||
        it->second.state != WaylandActivationMutationTicketState::COMPLETE)
      return false;
    m_tickets.erase(it);
    return true;
  }

private:
  struct Record
  {
    uint64_t ticketId{0};
    WaylandActivationReceiverQualification qualification;
    WaylandActivationMutationOperation operation{
        WaylandActivationMutationOperation::CANDIDATE_ACTIVATION};
    WaylandActivationMutationTicketState state{WaylandActivationMutationTicketState::CLAIMED};
    bool revoked{false};
    std::optional<WaylandActivationMutationOutcome> terminalOutcome;
  };

  mutable std::mutex m_mutex;
  uint64_t m_lastTicketId{0};
  uint64_t m_currentTicketId{0};
  std::unordered_map<uint64_t, Record> m_tickets;
};

enum class WaylandActivationMailboxSubmissionStatus
{
  ACCEPTED,
  INVALID,
  WRONG_TARGET,
  GENERATION_EXHAUSTED,
};

struct WaylandActivationMailboxSnapshot
{
  uint64_t lastMailboxRequestGeneration{0};
  std::optional<WaylandActivationMailboxRequest> currentRequest;
};

class CWaylandActivationMailboxAuthorityTarget final
  : public KODI::VIDEO::IVideoAuthorityDeferredTarget
{
public:
  explicit CWaylandActivationMailboxAuthorityTarget(
      KODI::VIDEO::VideoAuthorityRevocationTarget target)
    : m_target(target)
  {
  }

  [[nodiscard]] KODI::VIDEO::VideoAuthorityRevocationTarget GetTarget() const noexcept override
  {
    return m_target;
  }

  [[nodiscard]] KODI::VIDEO::VideoAuthorityDeferredBindingKind GetBindingKind()
      const noexcept override
  {
    return KODI::VIDEO::VideoAuthorityDeferredBindingKind::PRODUCTION;
  }

  [[nodiscard]] WaylandActivationMailboxSubmissionStatus SubmitSurface(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization,
      uint64_t surfaceLifetimeToken,
      uint64_t outputLifetimeGeneration,
      uint64_t bindingGeneration)
  {
    using namespace KODI::VIDEO;
    if (m_target != VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX)
      return WaylandActivationMailboxSubmissionStatus::WRONG_TARGET;
    if (!authorization.IsValid() || surfaceLifetimeToken == 0 || outputLifetimeGeneration == 0 ||
        bindingGeneration == 0)
    {
      return WaylandActivationMailboxSubmissionStatus::INVALID;
    }

    std::scoped_lock lock(m_mutex);
    if (m_lastMailboxRequestGeneration == std::numeric_limits<uint64_t>::max())
      return WaylandActivationMailboxSubmissionStatus::GENERATION_EXHAUSTED;

    WaylandActivationMailboxRequest request;
    request.target = VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX;
    request.operation = WaylandActivationMailboxOperation::SURFACE_CURRENT;
    request.mailboxRequestGeneration = ++m_lastMailboxRequestGeneration;
    request.surfaceLifetimeToken = surfaceLifetimeToken;
    request.outputLifetimeGeneration = outputLifetimeGeneration;
    request.bindingGeneration = bindingGeneration;
    request.authorization = authorization;
    request.preparedResourceGeneration = 0;
    if (!request.IsValid())
      return WaylandActivationMailboxSubmissionStatus::INVALID;

    m_currentRequest = std::move(request);
    return WaylandActivationMailboxSubmissionStatus::ACCEPTED;
  }

  [[nodiscard]] WaylandActivationMailboxSubmissionStatus SubmitImageDescription(
      const KODI::VIDEO::OutputPresentationAuthorization& authorization,
      uint64_t surfaceLifetimeToken,
      uint64_t outputLifetimeGeneration,
      uint64_t bindingGeneration,
      uint64_t preparedResourceGeneration)
  {
    using namespace KODI::VIDEO;
    if (m_target != VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
      return WaylandActivationMailboxSubmissionStatus::WRONG_TARGET;
    if (!authorization.IsValid() || surfaceLifetimeToken == 0 || outputLifetimeGeneration == 0 ||
        bindingGeneration == 0 || preparedResourceGeneration == 0)
      return WaylandActivationMailboxSubmissionStatus::INVALID;

    std::scoped_lock lock(m_mutex);
    if (m_lastMailboxRequestGeneration == std::numeric_limits<uint64_t>::max())
      return WaylandActivationMailboxSubmissionStatus::GENERATION_EXHAUSTED;

    WaylandActivationMailboxRequest request;
    request.target = VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX;
    request.operation = WaylandActivationMailboxOperation::IMAGE_DESCRIPTION_CURRENT;
    request.mailboxRequestGeneration = ++m_lastMailboxRequestGeneration;
    request.surfaceLifetimeToken = surfaceLifetimeToken;
    request.outputLifetimeGeneration = outputLifetimeGeneration;
    request.bindingGeneration = bindingGeneration;
    request.authorization = authorization;
    request.preparedResourceGeneration = preparedResourceGeneration;
    if (!request.IsValid())
      return WaylandActivationMailboxSubmissionStatus::INVALID;

    m_currentRequest = std::move(request);
    return WaylandActivationMailboxSubmissionStatus::ACCEPTED;
  }

  // HDR activation needs both independently-generated requests to name one exact
  // transition. Pair submission takes the surface mutex before the image mutex;
  // no caller enters this operation while holding either mailbox mutex.
  [[nodiscard]] static WaylandActivationMailboxSubmissionStatus SubmitPair(
      CWaylandActivationMailboxAuthorityTarget& surfaceMailbox,
      CWaylandActivationMailboxAuthorityTarget& imageDescriptionMailbox,
      const KODI::VIDEO::OutputPresentationAuthorization& authorization,
      uint64_t surfaceLifetimeToken,
      uint64_t outputLifetimeGeneration,
      uint64_t bindingGeneration,
      uint64_t preparedResourceGeneration)
  {
    using namespace KODI::VIDEO;

    if (&surfaceMailbox == &imageDescriptionMailbox ||
        surfaceMailbox.m_target != VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX ||
        imageDescriptionMailbox.m_target !=
            VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX)
    {
      return WaylandActivationMailboxSubmissionStatus::WRONG_TARGET;
    }
    if (!authorization.IsValid() || surfaceLifetimeToken == 0 || outputLifetimeGeneration == 0 ||
        bindingGeneration == 0 || preparedResourceGeneration == 0)
    {
      return WaylandActivationMailboxSubmissionStatus::INVALID;
    }

    std::unique_lock surfaceLock(surfaceMailbox.m_mutex);
    std::unique_lock imageDescriptionLock(imageDescriptionMailbox.m_mutex);
    if (surfaceMailbox.m_lastMailboxRequestGeneration == std::numeric_limits<uint64_t>::max() ||
        imageDescriptionMailbox.m_lastMailboxRequestGeneration ==
            std::numeric_limits<uint64_t>::max())
    {
      return WaylandActivationMailboxSubmissionStatus::GENERATION_EXHAUSTED;
    }

    WaylandActivationMailboxRequest surfaceRequest;
    surfaceRequest.target = VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX;
    surfaceRequest.operation = WaylandActivationMailboxOperation::SURFACE_CURRENT;
    surfaceRequest.mailboxRequestGeneration =
        surfaceMailbox.m_lastMailboxRequestGeneration + 1;
    surfaceRequest.surfaceLifetimeToken = surfaceLifetimeToken;
    surfaceRequest.outputLifetimeGeneration = outputLifetimeGeneration;
    surfaceRequest.bindingGeneration = bindingGeneration;
    surfaceRequest.authorization = authorization;

    WaylandActivationMailboxRequest imageDescriptionRequest;
    imageDescriptionRequest.target =
        VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX;
    imageDescriptionRequest.operation = WaylandActivationMailboxOperation::IMAGE_DESCRIPTION_CURRENT;
    imageDescriptionRequest.mailboxRequestGeneration =
        imageDescriptionMailbox.m_lastMailboxRequestGeneration + 1;
    imageDescriptionRequest.surfaceLifetimeToken = surfaceLifetimeToken;
    imageDescriptionRequest.outputLifetimeGeneration = outputLifetimeGeneration;
    imageDescriptionRequest.bindingGeneration = bindingGeneration;
    imageDescriptionRequest.authorization = authorization;
    imageDescriptionRequest.preparedResourceGeneration = preparedResourceGeneration;
    if (!surfaceRequest.IsValid() || !imageDescriptionRequest.IsValid())
      return WaylandActivationMailboxSubmissionStatus::INVALID;

    surfaceMailbox.m_lastMailboxRequestGeneration = surfaceRequest.mailboxRequestGeneration;
    imageDescriptionMailbox.m_lastMailboxRequestGeneration =
        imageDescriptionRequest.mailboxRequestGeneration;
    surfaceMailbox.m_currentRequest = std::move(surfaceRequest);
    imageDescriptionMailbox.m_currentRequest = std::move(imageDescriptionRequest);
    return WaylandActivationMailboxSubmissionStatus::ACCEPTED;
  }

  [[nodiscard]] WaylandActivationMailboxSnapshot GetMailboxSnapshot() const
  {
    std::scoped_lock lock(m_mutex);
    return {m_lastMailboxRequestGeneration, m_currentRequest};
  }

  void SetRevocationObserver(std::function<void()> observer)
  {
    std::scoped_lock lock(m_mutex);
    m_revocationObserver = std::move(observer);
  }

  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult Revoke(
      const KODI::VIDEO::VideoAuthorityDeferredTargetRequest& request) override
  {
    using namespace KODI::VIDEO;

    if (request.target != m_target ||
        (m_target != VideoAuthorityRevocationTarget::SURFACE_ACTIVATION_MAILBOX &&
         m_target != VideoAuthorityRevocationTarget::IMAGE_DESCRIPTION_ACTIVATION_MAILBOX))
    {
      return {m_target, VideoAuthorityTargetOutcome::FAILED,
              VideoAuthorityTargetObligation::NONE,
              VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
    }

    std::function<void()> revocationObserver;
    {
      std::scoped_lock lock(m_mutex);
      m_currentRequest.reset();
      revocationObserver = m_revocationObserver;
    }

    // The observer is deliberately invoked after the logical mailbox request has been
    // invalidated and after releasing the mailbox mutex. It may clear independent
    // authorization state but owns no mailbox generation and no physical resource.
    if (revocationObserver)
      revocationObserver();

    // 7F-A remains logical invalidation only. No native operation or physical
    // cleanup obligation exists until the later receiver/execution slices.
    return {m_target, VideoAuthorityTargetOutcome::NO_OBLIGATION,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::NONE, std::nullopt};
  }

private:
  KODI::VIDEO::VideoAuthorityRevocationTarget m_target;
  mutable std::mutex m_mutex;
  uint64_t m_lastMailboxRequestGeneration{0};
  std::optional<WaylandActivationMailboxRequest> m_currentRequest;
  std::function<void()> m_revocationObserver;
};

} // namespace KODI::WINDOWING::WAYLAND
