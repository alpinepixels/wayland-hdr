/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PendingPrimaryContributorQueue.h"

PendingPrimaryContributorQueue::RetainResult PendingPrimaryContributorQueue::Retain(
    const VideoPicture& picture,
    bool requiresExactContributor)
{
  if (!picture.sourceContributorIdentity.IsValid())
    return RetainResult::INVALID_PRIMARY;
  if (picture.sourceContributorIdentity.timelineGeneration != m_activeTimelineGeneration)
    return RetainResult::STALE_TIMELINE;
  if (IsAtCapacity())
    return RetainResult::CAPACITY_EXHAUSTED;

  m_pending.emplace_back();
  PendingPrimary& retained = m_pending.back();
  retained.picture.CopyRef(picture);
  retained.requiresExactContributor = requiresExactContributor;
  return RetainResult::RETAINED;
}

PendingPrimaryContributorQueue::CompleteResult PendingPrimaryContributorQueue::CompleteOldest(
    SecondaryVideoContributorMailbox& mailbox,
    VideoPicture& completed,
    const std::optional<LayeredRecoveryFact>& recoveryFact,
    LayeredRecoveryState layeredRecoveryState,
    bool secondaryTerminal)
{
  if (m_pending.empty())
    return CompleteResult::EMPTY;

  // A blocked FIFO head must not prevent an exact contributor for a later
  // retained primary from being removed from the bounded mailbox. Associate
  // those contributors in place, but continue to publish only the FIFO head.
  for (auto& pending : m_pending)
  {
    if (!pending.requiresExactContributor || pending.picture.enhancementContributor)
      continue;

    const SourceContributorIdentity pendingIdentity = pending.picture.sourceContributorIdentity;
    auto enhancement = mailbox.TakeExact(pendingIdentity);
    if (!enhancement)
      continue;

    if (!enhancement->IsValid() || enhancement->GetIdentity() != pendingIdentity ||
        enhancement->GetIdentity().timelineGeneration != m_activeTimelineGeneration)
    {
      pending.picture.Reset();
      continue;
    }
    // Retained primaries always belong to the current decoder epoch (an epoch
    // change invalidates this queue), so a contributor decoded under another
    // epoch is the stale one. Discard it; the primary keeps waiting for its own.
    if (enhancement->GetFacts().decoderEpoch != pending.picture.identity.epoch)
      continue;

    pending.picture.enhancementContributor =
        std::make_shared<SecondaryVideoContributorFrame>(std::move(*enhancement));
  }

  PendingPrimary& oldest = m_pending.front();
  const SourceContributorIdentity identity = oldest.picture.sourceContributorIdentity;
  if (!identity.IsValid() || identity.timelineGeneration != m_activeTimelineGeneration ||
      mailbox.GetActiveTimelineGeneration() != m_activeTimelineGeneration)
  {
    oldest.picture.Reset();
    m_pending.pop_front();
    return CompleteResult::STALE_PRIMARY_DISCARDED;
  }

  if (oldest.requiresExactContributor && !oldest.picture.enhancementContributor)
  {
    auto enhancement = mailbox.TakeExact(identity);
    // A contributor from another decoder epoch is never this primary's layer.
    if (enhancement && enhancement->IsValid() &&
        enhancement->GetFacts().decoderEpoch != oldest.picture.identity.epoch)
      enhancement.reset();
    if (!enhancement)
    {
      const bool unresolvedNonRecoverable =
          layeredRecoveryState == LayeredRecoveryState::UNRESOLVED && recoveryFact &&
          recoveryFact->qualification == LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE;
      const bool craLeadingRaslUnavailable =
          layeredRecoveryState == LayeredRecoveryState::CRA_LEADING_PICTURES && recoveryFact &&
          recoveryFact->qualification == LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE &&
          IsHevcRaslVcl(recoveryFact->firstVclNalType);
      if ((unresolvedNonRecoverable || craLeadingRaslUnavailable) &&
          recoveryFact->IsValidFor(identity, oldest.picture.identity.epoch))
      {
        oldest.picture.Reset();
        m_pending.pop_front();
        return CompleteResult::SECONDARY_RECOVERY_UNAVAILABLE;
      }
      if (secondaryTerminal)
      {
        // Every contributor the secondary decoder will ever produce has
        // already been offered and associated above, so this head's cannot
        // arrive. Waiting would strand it and everything behind it.
        completed.CopyRef(oldest.picture);
        oldest.picture.Reset();
        m_pending.pop_front();
        return CompleteResult::SECONDARY_TERMINAL;
      }
      return CompleteResult::WAITING_FOR_EXACT_CONTRIBUTOR;
    }

    if (!enhancement->IsValid() || enhancement->GetIdentity() != identity ||
        enhancement->GetIdentity().timelineGeneration != m_activeTimelineGeneration)
    {
      oldest.picture.Reset();
      m_pending.pop_front();
      return CompleteResult::STALE_PRIMARY_DISCARDED;
    }

    oldest.picture.enhancementContributor =
        std::make_shared<SecondaryVideoContributorFrame>(std::move(*enhancement));
  }

  if (oldest.requiresExactContributor &&
      (!oldest.picture.enhancementContributor ||
       !oldest.picture.enhancementContributor->IsValid() ||
       oldest.picture.enhancementContributor->GetIdentity() != identity ||
       oldest.picture.enhancementContributor->GetIdentity().timelineGeneration !=
           m_activeTimelineGeneration))
  {
    oldest.picture.Reset();
    m_pending.pop_front();
    return CompleteResult::STALE_PRIMARY_DISCARDED;
  }

  completed.CopyRef(oldest.picture);
  oldest.picture.Reset();
  m_pending.pop_front();
  return CompleteResult::COMPLETED;
}

std::vector<SourceContributorIdentity> PendingPrimaryContributorQueue::Invalidate(
    uint64_t activeTimelineGeneration)
{
  std::vector<SourceContributorIdentity> invalidated;
  invalidated.reserve(m_pending.size());
  for (auto& pending : m_pending)
  {
    invalidated.emplace_back(pending.picture.sourceContributorIdentity);
    pending.picture.Reset();
  }
  m_pending.clear();
  m_activeTimelineGeneration = activeTimelineGeneration;
  return invalidated;
}
