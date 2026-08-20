/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "SecondaryVideoContributor.h"

SecondaryVideoContributorFrame::SecondaryVideoContributorFrame(
    SourceContributorIdentity identity,
    OwnedSecondaryVideoContributorFrame decodedFrame,
    SourceContributorTimestamps timestamps,
    std::optional<KODI::VIDEO::VideoSourceColorState> colorState)
  : m_identity(identity),
    m_decodedFrame(std::move(decodedFrame)),
    m_timestamps(timestamps),
    m_colorState(std::move(colorState))
{
}

SecondaryVideoContributorFrame::CreateResult SecondaryVideoContributorFrame::Create(
    SourceContributorIdentity identity,
    OwnedSecondaryVideoContributorFrame decodedFrame,
    SourceContributorTimestamps timestamps,
    std::optional<KODI::VIDEO::VideoSourceColorState> colorState)
{
  if (!identity.IsValid())
    return {SecondaryVideoContributorFrameCreateStatus::INVALID_CONTRIBUTOR, std::nullopt};
  if (!decodedFrame)
    return {SecondaryVideoContributorFrameCreateStatus::MISSING_DECODED_FRAME, std::nullopt};
  if (colorState && !colorState->IsStructurallyValid())
    return {SecondaryVideoContributorFrameCreateStatus::INVALID_COLOR_STATE, std::nullopt};

  return {SecondaryVideoContributorFrameCreateStatus::CREATED,
          SecondaryVideoContributorFrame{identity, std::move(decodedFrame), timestamps,
                                         std::move(colorState)}};
}

bool SecondaryVideoContributorFrame::IsValid() const noexcept
{
  return m_identity.IsValid() && m_decodedFrame != nullptr &&
         (!m_colorState || m_colorState->IsStructurallyValid());
}

SecondaryVideoContributorMailboxOfferResult SecondaryVideoContributorMailbox::Offer(
    SecondaryVideoContributorFrame contributor)
{
  if (!contributor.IsValid())
    return SecondaryVideoContributorMailboxOfferResult::INVALID_CONTRIBUTOR;
  if (contributor.GetIdentity().timelineGeneration != m_activeTimelineGeneration)
    return SecondaryVideoContributorMailboxOfferResult::STALE_TIMELINE;
  if (m_pending)
    return SecondaryVideoContributorMailboxOfferResult::OCCUPIED;

  m_pending.emplace(std::move(contributor));
  return SecondaryVideoContributorMailboxOfferResult::ACCEPTED;
}

std::optional<SecondaryVideoContributorFrame> SecondaryVideoContributorMailbox::Take()
{
  if (!m_pending)
    return std::nullopt;

  std::optional<SecondaryVideoContributorFrame> contributor{std::move(m_pending)};
  m_pending.reset();
  return contributor;
}

SecondaryVideoContributorMailboxTimelineResult
SecondaryVideoContributorMailbox::SetActiveTimelineGeneration(uint64_t timelineGeneration)
{
  if (timelineGeneration == 0)
    return SecondaryVideoContributorMailboxTimelineResult::INVALID_TIMELINE;

  m_activeTimelineGeneration = timelineGeneration;
  m_pending.reset();
  return SecondaryVideoContributorMailboxTimelineResult::APPLIED;
}
