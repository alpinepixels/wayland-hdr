/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ActivationMailboxAuthorityTarget.h"

#include <mutex>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

enum class WaylandAuthoritativeActiveOutputState
{
  IMAGE_DESCRIPTION_ACTIVE,
  SDR_UNSET_ACTIVE,
};

struct WaylandAuthoritativeActiveOutputIdentity
{
  uint64_t surfaceMailboxRequestGeneration{0};
  uint64_t imageDescriptionMailboxRequestGeneration{0};
  uint64_t surfaceLifetimeToken{0};
  uint64_t outputLifetimeGeneration{0};
  uint64_t bindingGeneration{0};
  KODI::VIDEO::OutputPresentationAuthorization authorization;
  uint64_t preparedResourceGeneration{0};

  [[nodiscard]] bool IsValid() const
  {
    return surfaceMailboxRequestGeneration != 0 &&
           imageDescriptionMailboxRequestGeneration != 0 && surfaceLifetimeToken != 0 &&
           outputLifetimeGeneration != 0 && bindingGeneration != 0 && authorization.IsValid() &&
           preparedResourceGeneration != 0;
  }
};

[[nodiscard]] inline WaylandAuthoritativeActiveOutputIdentity
MakeWaylandAuthoritativeActiveOutputIdentity(
    const WaylandActivationReceiverQualification& qualification)
{
  return {qualification.surfaceMailboxRequestGeneration,
          qualification.imageDescriptionMailboxRequestGeneration,
          qualification.surfaceLifetimeToken,
          qualification.outputLifetimeGeneration,
          qualification.bindingGeneration,
          qualification.authorization,
          qualification.preparedResourceGeneration};
}

[[nodiscard]] inline bool SameWaylandAuthoritativeActiveOutputIdentity(
    const WaylandAuthoritativeActiveOutputIdentity& left,
    const WaylandAuthoritativeActiveOutputIdentity& right)
{
  return left.surfaceMailboxRequestGeneration == right.surfaceMailboxRequestGeneration &&
         left.imageDescriptionMailboxRequestGeneration ==
             right.imageDescriptionMailboxRequestGeneration &&
         left.surfaceLifetimeToken == right.surfaceLifetimeToken &&
         left.outputLifetimeGeneration == right.outputLifetimeGeneration &&
         left.bindingGeneration == right.bindingGeneration &&
         left.preparedResourceGeneration == right.preparedResourceGeneration &&
         SameActivationAuthorization(left.authorization, right.authorization);
}

struct WaylandAuthoritativeActiveOutputSnapshot
{
  WaylandAuthoritativeActiveOutputIdentity identity;
  WaylandAuthoritativeActiveOutputState state{
      WaylandAuthoritativeActiveOutputState::IMAGE_DESCRIPTION_ACTIVE};

  [[nodiscard]] bool IsValid() const { return identity.IsValid(); }
};

enum class WaylandActiveOutputCommitStatus
{
  INSTALLED,
  REPLACED,
  DUPLICATE,
  NOT_AUTHORITATIVE,
  STALE,
  INVALID,
};

class CWaylandActiveOutputAuthorityTarget final
  : public KODI::VIDEO::IVideoAuthorityDeferredTarget
{
public:
  [[nodiscard]] KODI::VIDEO::VideoAuthorityRevocationTarget GetTarget() const noexcept override
  {
    return KODI::VIDEO::VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY;
  }

  [[nodiscard]] KODI::VIDEO::VideoAuthorityDeferredBindingKind GetBindingKind()
      const noexcept override
  {
    return KODI::VIDEO::VideoAuthorityDeferredBindingKind::PRODUCTION;
  }

  [[nodiscard]] WaylandActiveOutputCommitStatus Commit(
      const WaylandAuthoritativeActiveOutputSnapshot& candidate,
      const WaylandActivationReceiverQualification& currentQualification,
      WaylandActivationMutationOutcome completionOutcome)
  {
    if (!candidate.IsValid() || !currentQualification.IsValid() || currentQualification.revoked)
      return WaylandActiveOutputCommitStatus::INVALID;
    if (completionOutcome != WaylandActivationMutationOutcome::AUTHORITATIVE_SUCCESS)
      return WaylandActiveOutputCommitStatus::NOT_AUTHORITATIVE;

    const auto currentIdentity =
        MakeWaylandAuthoritativeActiveOutputIdentity(currentQualification);
    if (!SameWaylandAuthoritativeActiveOutputIdentity(candidate.identity, currentIdentity))
      return WaylandActiveOutputCommitStatus::STALE;

    std::scoped_lock lock(m_mutex);
    if (!m_eligibleCandidate ||
        !SameWaylandAuthoritativeActiveOutputIdentity(*m_eligibleCandidate, candidate.identity))
    {
      return WaylandActiveOutputCommitStatus::STALE;
    }
    if (m_current &&
        SameWaylandAuthoritativeActiveOutputIdentity(m_current->identity, candidate.identity) &&
        m_current->state == candidate.state)
    {
      return WaylandActiveOutputCommitStatus::DUPLICATE;
    }

    const bool replacing = m_current.has_value();
    m_current = candidate;
    return replacing ? WaylandActiveOutputCommitStatus::REPLACED
                     : WaylandActiveOutputCommitStatus::INSTALLED;
  }

  [[nodiscard]] bool QualifyCandidate(
      const WaylandActivationReceiverQualification& qualification,
      WaylandActivationReceiverStatus receiverStatus)
  {
    std::scoped_lock lock(m_mutex);
    if (receiverStatus != WaylandActivationReceiverStatus::READY || !qualification.IsValid() ||
        qualification.revoked)
    {
      m_eligibleCandidate.reset();
      return false;
    }

    m_eligibleCandidate = MakeWaylandAuthoritativeActiveOutputIdentity(qualification);
    return true;
  }

  [[nodiscard]] std::optional<WaylandAuthoritativeActiveOutputSnapshot> GetSnapshot() const
  {
    std::scoped_lock lock(m_mutex);
    return m_current;
  }

  [[nodiscard]] KODI::VIDEO::VideoAuthorityTargetResult Revoke(
      const KODI::VIDEO::VideoAuthorityDeferredTargetRequest& request) override
  {
    using namespace KODI::VIDEO;
    constexpr auto target = VideoAuthorityRevocationTarget::ACTIVE_OUTPUT_RESOURCE_AUTHORITY;

    if (request.target != target ||
        ValidateVideoAuthorityRevocationRequest(request.revocation) !=
            VideoAuthorityRevocationValidationStatus::VALID)
    {
      return {target, VideoAuthorityTargetOutcome::FAILED, VideoAuthorityTargetObligation::NONE,
              VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
    }

    const auto* rules = GetVideoAuthorityRevocationTargetRules(request.revocation.event);
    bool mapped = false;
    if (rules)
    {
      for (const auto& rule : *rules)
        mapped = mapped || rule.target == target;
    }
    if (!mapped)
    {
      return {target, VideoAuthorityTargetOutcome::FAILED, VideoAuthorityTargetObligation::NONE,
              VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
    }

    std::scoped_lock lock(m_mutex);
    m_eligibleCandidate.reset();
    if (!m_current)
    {
      return {target, VideoAuthorityTargetOutcome::NO_OBLIGATION,
              VideoAuthorityTargetObligation::NONE, VideoAuthorityTargetFailureReason::NONE,
              std::nullopt};
    }

    m_current.reset();
    return {target, VideoAuthorityTargetOutcome::LOGICAL_AUTHORITY_REVOKED,
            VideoAuthorityTargetObligation::LOGICAL_AUTHORITY,
            VideoAuthorityTargetFailureReason::NONE, std::nullopt};
  }

private:
  mutable std::mutex m_mutex;
  std::optional<WaylandAuthoritativeActiveOutputIdentity> m_eligibleCandidate;
  std::optional<WaylandAuthoritativeActiveOutputSnapshot> m_current;
};

} // namespace KODI::WINDOWING::WAYLAND
