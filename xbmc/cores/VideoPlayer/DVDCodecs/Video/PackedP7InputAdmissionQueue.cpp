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
  if (Find(identity))
    return AdmitResult::RETRY_EXISTING;
  if (m_primaryConsumed.contains(identity))
    return AdmitResult::PRIMARY_ALREADY_CONSUMED;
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
  for (auto& admission : m_admissions)
  {
    if (!admission.primaryConsumed)
      return &admission;
  }
  return nullptr;
}

const PackedP7InputAdmissionQueue::Admission*
PackedP7InputAdmissionQueue::OldestPrimary() const noexcept
{
  for (const auto& admission : m_admissions)
  {
    if (!admission.primaryConsumed)
      return &admission;
  }
  return nullptr;
}

PackedP7InputAdmissionQueue::Admission* PackedP7InputAdmissionQueue::OldestSecondary() noexcept
{
  for (auto& admission : m_admissions)
  {
    if (!admission.secondaryConsumed)
      return &admission;
  }
  return nullptr;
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

void PackedP7InputAdmissionQueue::PruneCompleted() noexcept
{
  while (!m_admissions.empty() && m_admissions.front().primaryConsumed &&
         m_admissions.front().secondaryConsumed)
  {
    m_admissions.pop_front();
  }
}

PackedP7InputAdmissionQueue::CommitPrimaryResult
PackedP7InputAdmissionQueue::CommitOldestPrimary(const SourceContributorIdentity& identity) noexcept
{
  auto primary = OldestPrimary();
  if (!primary)
    return CommitPrimaryResult::MISSING;
  if (primary->identity != identity)
    return CommitPrimaryResult::NOT_OLDEST;

  m_primaryConsumed.insert(identity);
  primary->primaryConsumed = true;
  PruneCompleted();
  return CommitPrimaryResult::COMMITTED;
}

void PackedP7InputAdmissionQueue::Reset() noexcept
{
  m_admissions.clear();
  m_primaryConsumed.clear();
}
