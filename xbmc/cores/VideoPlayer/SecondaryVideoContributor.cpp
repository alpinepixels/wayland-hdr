/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "SecondaryVideoContributor.h"

#include <algorithm>

SecondaryVideoContributorFrame::SecondaryVideoContributorFrame(
    SourceContributorIdentity identity,
    OwnedSecondaryVideoContributorFrame decodedFrame,
    SourceContributorTimestamps timestamps,
    std::optional<KODI::VIDEO::VideoSourceColorState> colorState,
    uint32_t decoderEpoch,
    SourceContributorIdentity sourcePacket)
  : m_identity(identity),
    m_facts{identity, decoderEpoch, timestamps, colorState, sourcePacket},
    m_decodedFrame(std::move(decodedFrame)),
    m_timestamps(timestamps),
    m_colorState(std::move(colorState))
{
}

SecondaryVideoContributorFrame::CreateResult SecondaryVideoContributorFrame::Create(
    SourceContributorIdentity identity,
    OwnedSecondaryVideoContributorFrame decodedFrame,
    SourceContributorTimestamps timestamps,
    std::optional<KODI::VIDEO::VideoSourceColorState> colorState,
    uint32_t decoderEpoch,
    SourceContributorIdentity sourcePacket)
{
  if (!identity.IsValid())
    return {SecondaryVideoContributorFrameCreateStatus::INVALID_CONTRIBUTOR, std::nullopt};
  // Without a separately established association the contributor is
  // associated with the access unit it was decoded from.
  if (!sourcePacket.IsValid())
    sourcePacket = identity;
  if (sourcePacket.timelineGeneration != identity.timelineGeneration)
    return {SecondaryVideoContributorFrameCreateStatus::INVALID_CONTRIBUTOR, std::nullopt};
  if (!decodedFrame)
    return {SecondaryVideoContributorFrameCreateStatus::MISSING_DECODED_FRAME, std::nullopt};
  if (colorState && !colorState->IsStructurallyValid())
    return {SecondaryVideoContributorFrameCreateStatus::INVALID_COLOR_STATE, std::nullopt};

  return {SecondaryVideoContributorFrameCreateStatus::CREATED,
          SecondaryVideoContributorFrame{identity, std::move(decodedFrame), timestamps,
                                         std::move(colorState), decoderEpoch, sourcePacket}};
}

bool SecondaryVideoContributorFrame::IsValid() const noexcept
{
  return m_identity.IsValid() && m_decodedFrame != nullptr &&
         m_facts.IsStructurallyValid() && (!m_colorState || m_colorState->IsStructurallyValid());
}

SecondaryVideoContributorMailboxOfferResult SecondaryVideoContributorMailbox::Offer(
    SecondaryVideoContributorFrame&& contributor)
{
  if (!contributor.IsValid())
    return SecondaryVideoContributorMailboxOfferResult::INVALID_CONTRIBUTOR;
  if (contributor.GetIdentity().timelineGeneration != m_activeTimelineGeneration)
    return SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE;
  if (const auto withdrawn =
          std::find(m_withdrawn.begin(), m_withdrawn.end(), contributor.GetIdentity());
      withdrawn != m_withdrawn.end())
  {
    // Its primary was discarded: the mailbox takes ownership and releases it.
    m_withdrawn.erase(withdrawn);
    SecondaryVideoContributorFrame retired{std::move(contributor)};
    return SecondaryVideoContributorMailboxOfferResult::ACCEPTED;
  }
  if (m_maximumDepth != 0 && m_pending.size() >= m_maximumDepth)
    return SecondaryVideoContributorMailboxOfferResult::OCCUPIED;

  m_pending.emplace_back(std::move(contributor));
  return SecondaryVideoContributorMailboxOfferResult::ACCEPTED;
}

std::optional<SecondaryVideoContributorFrame> SecondaryVideoContributorMailbox::Take()
{
  if (m_pending.empty())
    return std::nullopt;

  std::optional<SecondaryVideoContributorFrame> contributor{std::move(m_pending.front())};
  m_pending.pop_front();
  return contributor;
}

std::optional<SecondaryVideoContributorFrame> SecondaryVideoContributorMailbox::TakeExact(
    const SourceContributorIdentity& primaryIdentity)
{
  if (!primaryIdentity.IsValid())
    return std::nullopt;

  const auto contributor = std::find_if(
      m_pending.begin(), m_pending.end(), [&primaryIdentity](const auto& pending)
      { return pending.GetIdentity() == primaryIdentity; });
  if (contributor == m_pending.end())
    return std::nullopt;

  std::optional<SecondaryVideoContributorFrame> exact{std::move(*contributor)};
  m_pending.erase(contributor);
  return exact;
}

void SecondaryVideoContributorMailbox::Withdraw(const SourceContributorIdentity& primaryIdentity)
{
  if (!primaryIdentity.IsValid() ||
      primaryIdentity.timelineGeneration != m_activeTimelineGeneration)
    return;
  const auto pending =
      std::find_if(m_pending.begin(), m_pending.end(), [&primaryIdentity](const auto& candidate)
                   { return candidate.GetIdentity() == primaryIdentity; });
  if (pending != m_pending.end())
  {
    m_pending.erase(pending);
    return;
  }
  if (std::find(m_withdrawn.begin(), m_withdrawn.end(), primaryIdentity) == m_withdrawn.end())
    m_withdrawn.push_back(primaryIdentity);
}

bool SecondaryVideoContributorMailbox::HasExact(
    const SourceContributorIdentity& primaryIdentity) const noexcept
{
  return primaryIdentity.IsValid() &&
         std::find_if(m_pending.cbegin(), m_pending.cend(), [&primaryIdentity](const auto& pending)
         { return pending.GetIdentity() == primaryIdentity; }) != m_pending.cend();
}

SecondaryVideoContributorMailboxTimelineResult
SecondaryVideoContributorMailbox::SetActiveTimelineGeneration(uint64_t timelineGeneration)
{
  if (timelineGeneration == 0)
    return SecondaryVideoContributorMailboxTimelineResult::INVALID_TIMELINE;

  m_activeTimelineGeneration = timelineGeneration;
  m_pending.clear();
  m_withdrawn.clear();
  return SecondaryVideoContributorMailboxTimelineResult::APPLIED;
}
