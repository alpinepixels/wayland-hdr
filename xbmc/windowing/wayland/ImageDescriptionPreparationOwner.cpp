/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "ImageDescriptionPreparationOwner.h"

#include <limits>
#include <stdexcept>
#include <utility>

namespace KODI::WINDOWING::WAYLAND
{
namespace
{
using KODI::VIDEO::VideoAuthorityCleanupDiagnostic;
using KODI::VIDEO::VideoAuthorityCleanupIdentity;
using KODI::VIDEO::VideoAuthorityCleanupObligationSnapshot;
using KODI::VIDEO::VideoAuthorityCleanupState;
using KODI::VIDEO::VideoAuthorityDeferredTargetRequest;
using KODI::VIDEO::VideoAuthorityRevocationScope;
using KODI::VIDEO::VideoAuthorityRevocationTarget;
using KODI::VIDEO::VideoAuthorityTargetFailureReason;
using KODI::VIDEO::VideoAuthorityTargetObligation;
using KODI::VIDEO::VideoAuthorityTargetOutcome;
using KODI::VIDEO::VideoAuthorityTargetResult;

constexpr VideoAuthorityRevocationTarget TARGET{
    VideoAuthorityRevocationTarget::PREPARING_RESOURCE_OWNER};

uint64_t NextOwnerIdentity()
{
  static std::mutex mutex;
  static uint64_t nextIdentity{1};

  std::unique_lock lock(mutex);
  if (nextIdentity == std::numeric_limits<uint64_t>::max())
    throw std::overflow_error("Wayland image-description owner identity exhausted");
  return nextIdentity++;
}

uint64_t ResolveOwnerIdentity(uint64_t requestedIdentity)
{
  return requestedIdentity != 0 ? requestedIdentity : NextOwnerIdentity();
}

bool RequestRetirement(
    const std::shared_ptr<CWaylandImageDescriptionPreparation>& preparation)
{
  if (!preparation)
    return true;

  const auto completion = preparation->GetPhysicalCompletionRecord();
  if (!completion)
    return false;

  const auto retirement = preparation->Retire();
  if (completion->GetSnapshot().complete)
    return true;

  return retirement == WaylandImageDescriptionRetirementResult::ACCEPTED ||
         retirement == WaylandImageDescriptionRetirementResult::DUPLICATE;
}

bool HasRequiredScope(const VideoAuthorityDeferredTargetRequest& request)
{
  return request.target == TARGET &&
         KODI::VIDEO::HasVideoAuthorityRevocationScopes(
             request.revocation.scopes, VideoAuthorityRevocationScope::PLATFORM_PREPARATION);
}
} // namespace

CWaylandImageDescriptionPreparationOwner::CWaylandImageDescriptionPreparationOwner(
    uint64_t ownerIdentity)
  : m_ownerIdentity(ResolveOwnerIdentity(ownerIdentity))
{
}

VideoAuthorityRevocationTarget
CWaylandImageDescriptionPreparationOwner::GetTarget() const noexcept
{
  return TARGET;
}

KODI::VIDEO::VideoAuthorityDeferredBindingKind
CWaylandImageDescriptionPreparationOwner::GetBindingKind() const noexcept
{
  return KODI::VIDEO::VideoAuthorityDeferredBindingKind::PRODUCTION;
}

bool CWaylandImageDescriptionPreparationOwner::AdvanceRevocationGenerationLocked()
{
  if (m_revocationGeneration == std::numeric_limits<uint64_t>::max())
    return false;
  ++m_revocationGeneration;
  return true;
}

VideoAuthorityTargetResult CWaylandImageDescriptionPreparationOwner::NoObligation() const
{
  return {TARGET, VideoAuthorityTargetOutcome::NO_OBLIGATION,
          VideoAuthorityTargetObligation::NONE, VideoAuthorityTargetFailureReason::NONE,
          std::nullopt};
}

VideoAuthorityTargetResult CWaylandImageDescriptionPreparationOwner::CleanupResult(
    VideoAuthorityTargetOutcome outcome,
    VideoAuthorityCleanupState state,
    uint64_t preparedResourceGeneration) const
{
  VideoAuthorityCleanupObligationSnapshot cleanup{
      TARGET,
      state,
      VideoAuthorityCleanupIdentity{m_ownerIdentity, preparedResourceGeneration},
      VideoAuthorityCleanupDiagnostic::NATIVE_RESOURCE_RETIREMENT};
  return {TARGET, outcome, VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL,
          VideoAuthorityTargetFailureReason::NONE, std::move(cleanup)};
}

VideoAuthorityTargetResult CWaylandImageDescriptionPreparationOwner::FailedCleanupResult(
    uint64_t preparedResourceGeneration) const
{
  std::optional<VideoAuthorityCleanupObligationSnapshot> cleanup;
  if (m_ownerIdentity != 0 && preparedResourceGeneration != 0)
  {
    cleanup = VideoAuthorityCleanupObligationSnapshot{
        TARGET,
        VideoAuthorityCleanupState::PENDING,
        VideoAuthorityCleanupIdentity{m_ownerIdentity, preparedResourceGeneration},
        VideoAuthorityCleanupDiagnostic::NATIVE_RESOURCE_RETIREMENT};
  }
  return {TARGET, VideoAuthorityTargetOutcome::FAILED,
          cleanup ? VideoAuthorityTargetObligation::LOGICAL_AND_PHYSICAL
                  : VideoAuthorityTargetObligation::NONE,
          VideoAuthorityTargetFailureReason::LOGICAL_MUTATION_FAILED, std::move(cleanup)};
}

VideoAuthorityTargetResult
CWaylandImageDescriptionPreparationOwner::RevokeCurrentPreparation()
{
  std::shared_ptr<CWaylandImageDescriptionPreparation> preparation;
  uint64_t preparedResourceGeneration{0};
  {
    std::unique_lock lock(m_mutex);
    preparation = m_currentPreparation;
    if (preparation)
      preparedResourceGeneration = preparation->GetSnapshot().preparedResourceGeneration;

    if (!AdvanceRevocationGenerationLocked())
      return FailedCleanupResult(preparedResourceGeneration);
    if (!preparation)
      return NoObligation();
  }

  const auto completion = preparation->GetPhysicalCompletionRecord();
  if (!completion || preparedResourceGeneration == 0)
    return FailedCleanupResult(preparedResourceGeneration);

  const auto retirement = preparation->Retire();
  const auto physical = completion->GetSnapshot();
  if (physical.complete)
  {
    std::unique_lock lock(m_mutex);
    if (m_currentPreparation == preparation)
      m_currentPreparation.reset();
    return CleanupResult(VideoAuthorityTargetOutcome::CLEANUP_COMPLETE,
                         VideoAuthorityCleanupState::COMPLETE,
                         preparedResourceGeneration);
  }

  switch (retirement)
  {
    case WaylandImageDescriptionRetirementResult::ACCEPTED:
    case WaylandImageDescriptionRetirementResult::DUPLICATE:
      return CleanupResult(VideoAuthorityTargetOutcome::CLEANUP_PENDING,
                           VideoAuthorityCleanupState::PENDING,
                           preparedResourceGeneration);
    case WaylandImageDescriptionRetirementResult::STALE:
      break;
    case WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED:
    case WaylandImageDescriptionRetirementResult::OWNER_UNAVAILABLE:
    case WaylandImageDescriptionRetirementResult::INVALID_OWNER_TASK:
      return FailedCleanupResult(preparedResourceGeneration);
  }

  const auto after = completion->GetSnapshot();
  if (after.complete)
  {
    std::unique_lock lock(m_mutex);
    if (m_currentPreparation == preparation)
      m_currentPreparation.reset();
    return CleanupResult(VideoAuthorityTargetOutcome::CLEANUP_COMPLETE,
                         VideoAuthorityCleanupState::COMPLETE,
                         preparedResourceGeneration);
  }
  return FailedCleanupResult(preparedResourceGeneration);
}

VideoAuthorityTargetResult CWaylandImageDescriptionPreparationOwner::Revoke(
    const VideoAuthorityDeferredTargetRequest& request)
{
  if (!HasRequiredScope(request))
  {
    return {TARGET, VideoAuthorityTargetOutcome::FAILED,
            VideoAuthorityTargetObligation::NONE,
            VideoAuthorityTargetFailureReason::INVALID_RESULT, std::nullopt};
  }
  return RevokeCurrentPreparation();
}

bool CWaylandImageDescriptionPreparationOwner::SetBindingGeneration(
    uint64_t bindingGeneration)
{
  if (bindingGeneration == 0)
    return false;

  std::shared_ptr<CWaylandImageDescriptionPreparation> stale;
  {
    std::unique_lock lock(m_mutex);
    if (m_shutdownPending || m_shutdownComplete)
      return false;
    if (m_bindingGeneration == bindingGeneration)
      return true;
    if (!AdvanceRevocationGenerationLocked())
      return false;

    stale = m_currentPreparation;
    m_bindingGeneration = bindingGeneration;
    m_surfaceLifetimeToken = 0;
  }

  // Keep the exact preparation retained until physical completion is visible.
  // A rejected cleanup request therefore remains retryable through Revoke() or
  // PrepareForOwnerAdmissionClose().
  return RequestRetirement(stale);
}

bool CWaylandImageDescriptionPreparationOwner::ClearBindingGeneration(
    uint64_t bindingGeneration)
{
  std::shared_ptr<CWaylandImageDescriptionPreparation> stale;
  {
    std::unique_lock lock(m_mutex);
    if (bindingGeneration == 0 || bindingGeneration != m_bindingGeneration)
      return true;
    if (!AdvanceRevocationGenerationLocked())
      return false;

    stale = m_currentPreparation;
    m_bindingGeneration = 0;
    m_surfaceLifetimeToken = 0;
  }

  return RequestRetirement(stale);
}

bool CWaylandImageDescriptionPreparationOwner::ResumeAfterOwnerAdmissionOpen()
{
  std::unique_lock lock(m_mutex);
  if (m_shutdownPending || m_bindingGeneration == 0)
    return false;
  if (!m_shutdownComplete)
    return true;

  if (m_currentPreparation)
  {
    const auto completion = m_currentPreparation->GetPhysicalCompletionRecord();
    if (!completion || !completion->GetSnapshot().complete)
      return false;
    m_currentPreparation.reset();
  }

  m_shutdownComplete = false;
  return true;
}

uint64_t CWaylandImageDescriptionPreparationOwner::BeginSurfaceLifetime()
{
  std::unique_lock lock(m_mutex);
  if (m_bindingGeneration == 0 || m_shutdownPending || m_shutdownComplete)
    return 0;
  if (m_surfaceLifetimeToken != 0)
    return m_surfaceLifetimeToken;
  if (m_lastSurfaceLifetimeToken == std::numeric_limits<uint64_t>::max())
    return 0;
  m_surfaceLifetimeToken = ++m_lastSurfaceLifetimeToken;
  return m_surfaceLifetimeToken;
}

bool CWaylandImageDescriptionPreparationOwner::EndSurfaceLifetime()
{
  std::shared_ptr<CWaylandImageDescriptionPreparation> stale;
  {
    std::unique_lock lock(m_mutex);
    if (m_surfaceLifetimeToken == 0)
      return true;
    if (!AdvanceRevocationGenerationLocked())
      return false;

    m_surfaceLifetimeToken = 0;
    stale = m_currentPreparation;
  }

  return RequestRetirement(stale);
}

bool CWaylandImageDescriptionPreparationOwner::ValidateRequest(
    const WaylandImageDescriptionPreparationRequest& request) const
{
  std::unique_lock lock(m_mutex);
  return !m_shutdownPending && !m_shutdownComplete && request.IsValid() &&
         request.bindingGeneration == m_bindingGeneration &&
         request.surfaceLifetimeToken == m_surfaceLifetimeToken &&
         request.revocationGeneration == m_revocationGeneration;
}

bool CWaylandImageDescriptionPreparationOwner::AdoptPreparation(
    std::shared_ptr<CWaylandImageDescriptionPreparation> preparation)
{
  if (!preparation)
    return false;

  const auto snapshot = preparation->GetSnapshot();
  if (!snapshot.request.IsValid())
    return false;

  std::shared_ptr<CWaylandImageDescriptionPreparation> previous;
  {
    std::unique_lock lock(m_mutex);
    if (m_shutdownPending || m_shutdownComplete ||
        snapshot.request.bindingGeneration != m_bindingGeneration ||
        snapshot.request.surfaceLifetimeToken != m_surfaceLifetimeToken ||
        snapshot.request.revocationGeneration != m_revocationGeneration)
    {
      return false;
    }

    if (m_currentPreparation)
    {
      const auto completion = m_currentPreparation->GetPhysicalCompletionRecord();
      if (!completion || !completion->GetSnapshot().complete)
        return false;
      previous = std::move(m_currentPreparation);
    }
    m_currentPreparation = std::move(preparation);
  }
  if (previous)
    static_cast<void>(previous->Retire());
  return true;
}

WaylandImageDescriptionAttachmentResult
CWaylandImageDescriptionPreparationOwner::RequestAttachment(uint64_t preparedResourceGeneration)
{
  if (preparedResourceGeneration == 0)
    return WaylandImageDescriptionAttachmentResult::STALE;

  std::shared_ptr<CWaylandImageDescriptionPreparation> preparation;
  {
    std::unique_lock lock(m_mutex);
    if (m_shutdownPending || m_shutdownComplete || !m_currentPreparation)
      return WaylandImageDescriptionAttachmentResult::STALE;

    const auto snapshot = m_currentPreparation->GetSnapshot();
    if (snapshot.preparedResourceGeneration != preparedResourceGeneration)
      return WaylandImageDescriptionAttachmentResult::STALE;

    preparation = m_currentPreparation;
  }

  return preparation->RequestAttachment();
}

WaylandImageDescriptionPromotionTransferResult
CWaylandImageDescriptionPreparationOwner::TransferReadyForPromotion(
    const WaylandImageDescriptionPreparationSnapshot& expected)
{
  if (expected.preparedResourceGeneration == 0)
  {
    return {WaylandImageDescriptionPromotionTransferStatus::STALE, std::nullopt};
  }

  std::unique_lock lock(m_mutex);
  if (m_shutdownPending || m_shutdownComplete || !m_currentPreparation)
    return {WaylandImageDescriptionPromotionTransferStatus::STALE, std::nullopt};

  const auto current = m_currentPreparation->GetSnapshot();
  if (current.preparedResourceGeneration != expected.preparedResourceGeneration ||
      current.state != WaylandImageDescriptionPreparationState::READY ||
      current.request.bindingGeneration != expected.request.bindingGeneration ||
      current.request.surfaceLifetimeToken != expected.request.surfaceLifetimeToken ||
      current.request.revocationGeneration != expected.request.revocationGeneration)
  {
    return {WaylandImageDescriptionPromotionTransferStatus::STALE, std::nullopt};
  }

  auto result = m_currentPreparation->TransferReadyForPromotion(expected);
  if (result.IsTransferred())
    m_currentPreparation.reset();
  return result;
}

WaylandImageDescriptionRetirementResult
CWaylandImageDescriptionPreparationOwner::RetireExactPreparation(
    uint64_t preparedResourceGeneration)
{
  if (preparedResourceGeneration == 0)
    return WaylandImageDescriptionRetirementResult::STALE;

  std::shared_ptr<CWaylandImageDescriptionPreparation> preparation;
  {
    std::unique_lock lock(m_mutex);
    if (m_shutdownPending || m_shutdownComplete || !m_currentPreparation)
      return WaylandImageDescriptionRetirementResult::STALE;
    const auto snapshot = m_currentPreparation->GetSnapshot();
    if (snapshot.preparedResourceGeneration != preparedResourceGeneration)
      return WaylandImageDescriptionRetirementResult::STALE;
    preparation = m_currentPreparation;
  }
  return preparation->Retire();
}

bool CWaylandImageDescriptionPreparationOwner::ReleaseCompletedPreparation()
{
  std::unique_lock lock(m_mutex);
  if (!m_currentPreparation)
    return true;

  const auto completion = m_currentPreparation->GetPhysicalCompletionRecord();
  if (!completion || !completion->GetSnapshot().complete)
    return false;

  m_currentPreparation.reset();
  return true;
}

bool CWaylandImageDescriptionPreparationOwner::PrepareForOwnerAdmissionClose(
    std::chrono::milliseconds timeout)
{
  return PrepareForOwnerAdmissionCloseImpl(timeout);
}

bool CWaylandImageDescriptionPreparationOwner::PrepareForOwnerAdmissionClose()
{
  return PrepareForOwnerAdmissionCloseImpl(std::nullopt);
}

bool CWaylandImageDescriptionPreparationOwner::PrepareForOwnerAdmissionCloseImpl(
    std::optional<std::chrono::milliseconds> timeout)
{
  std::shared_ptr<CWaylandImageDescriptionPreparation> preparation;
  {
    std::unique_lock lock(m_mutex);
    if (m_shutdownComplete && !m_currentPreparation)
      return true;

    if (!m_shutdownPending)
    {
      if (!AdvanceRevocationGenerationLocked())
        return false;
      m_shutdownPending = true;
      m_surfaceLifetimeToken = 0;
    }

    preparation = m_currentPreparation;
    if (!preparation)
    {
      m_shutdownPending = false;
      m_shutdownComplete = true;
      return true;
    }
  }

  const auto completion = preparation->GetPhysicalCompletionRecord();
  if (!completion)
    return false;

  const auto retirement = preparation->Retire();
  if (retirement == WaylandImageDescriptionRetirementResult::ADMISSION_CLOSED ||
      retirement == WaylandImageDescriptionRetirementResult::OWNER_UNAVAILABLE ||
      retirement == WaylandImageDescriptionRetirementResult::INVALID_OWNER_TASK)
  {
    return false;
  }

  if (timeout ? !completion->WaitForComplete(*timeout) : !completion->WaitForComplete())
    return false;

  std::unique_lock lock(m_mutex);
  if (m_currentPreparation == preparation)
    m_currentPreparation.reset();
  m_shutdownPending = false;
  m_shutdownComplete = true;
  return true;
}

WaylandImageDescriptionPreparationOwnerSnapshot
CWaylandImageDescriptionPreparationOwner::GetSnapshot() const
{
  std::unique_lock lock(m_mutex);
  uint64_t preparedResourceGeneration{0};
  if (m_currentPreparation)
    preparedResourceGeneration = m_currentPreparation->GetSnapshot().preparedResourceGeneration;
  return {m_ownerIdentity,
          m_bindingGeneration,
          m_surfaceLifetimeToken,
          m_lastSurfaceLifetimeToken,
          m_revocationGeneration,
          preparedResourceGeneration,
          m_shutdownPending,
          m_shutdownComplete};
}

bool CWaylandImageDescriptionPreparationOwner::HasCandidateScopedPreparation() const
{
  std::unique_lock lock(m_mutex);
  return m_currentPreparation &&
         m_currentPreparation->GetSnapshot().request.candidateIdentity.has_value();
}

} // namespace KODI::WINDOWING::WAYLAND
