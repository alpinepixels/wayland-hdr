/*
 *  Copyright (C) 2026 Team Kodi
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PackedP7InputAdmissionQueue.h"

PackedP7InputAdmissionQueue::AdmitResult PackedP7InputAdmissionQueue::Admit(
    OwnedFFmpegVideoPacket packet,
    SourcePacketFacts facts)
{
  const auto* provenance = packet ? GetFFmpegVideoPacketProvenance(packet->opaque_ref) : nullptr;
  if (!provenance || !provenance->contributor.IsValid())
    return AdmitResult::INVALID_PACKET;

  const SourceContributorIdentity identity = provenance->contributor;
  if (m_primaryConsumed.contains(identity))
    return AdmitResult::PRIMARY_ALREADY_CONSUMED;
  if (Find(identity))
    return AdmitResult::RETRY_EXISTING;
  if (IsAtCapacity())
    return AdmitResult::CAPACITY_EXHAUSTED;

  Admission admission;
  admission.identity = identity;
  admission.primaryPacket = std::move(packet);
  admission.facts = facts;
  m_admissions.emplace_back(std::move(admission));
  return AdmitResult::ADMITTED;
}

PackedP7InputAdmissionQueue::Admission* PackedP7InputAdmissionQueue::Find(
    const SourceContributorIdentity& identity) noexcept
{
  for (Admission& admission : m_admissions)
  {
    if (admission.identity == identity)
      return &admission;
  }
  return nullptr;
}

const PackedP7InputAdmissionQueue::Admission* PackedP7InputAdmissionQueue::Find(
    const SourceContributorIdentity& identity) const noexcept
{
  for (const Admission& admission : m_admissions)
  {
    if (admission.identity == identity)
      return &admission;
  }
  return nullptr;
}

PackedP7InputAdmissionQueue::Admission* PackedP7InputAdmissionQueue::OldestPrimary() noexcept
{
  return m_admissions.empty() ? nullptr : &m_admissions.front();
}

const PackedP7InputAdmissionQueue::Admission*
PackedP7InputAdmissionQueue::OldestPrimary() const noexcept
{
  return m_admissions.empty() ? nullptr : &m_admissions.front();
}

bool PackedP7InputAdmissionQueue::IsPrimaryConsumed(
    const SourceContributorIdentity& identity) const noexcept
{
  return m_primaryConsumed.contains(identity);
}

bool PackedP7InputAdmissionQueue::MarkSecondaryConsumed(
    const SourceContributorIdentity& identity) noexcept
{
  Admission* admission = Find(identity);
  if (!admission)
    return false;
  admission->secondaryConsumed = true;
  return true;
}

void PackedP7InputAdmissionQueue::MarkAllSecondaryConsumed() noexcept
{
  for (auto& admission : m_admissions)
    admission.secondaryConsumed = true;
}

PackedP7InputAdmissionQueue::CommitPrimaryResult
PackedP7InputAdmissionQueue::CommitOldestPrimary(const SourceContributorIdentity& identity) noexcept
{
  if (m_admissions.empty())
    return CommitPrimaryResult::MISSING;
  if (m_admissions.front().identity != identity)
    return CommitPrimaryResult::NOT_OLDEST;

  m_primaryConsumed.insert(identity);
  m_admissions.pop_front();
  return CommitPrimaryResult::COMMITTED;
}

void PackedP7InputAdmissionQueue::Reset() noexcept
{
  m_admissions.clear();
  m_primaryConsumed.clear();
}
