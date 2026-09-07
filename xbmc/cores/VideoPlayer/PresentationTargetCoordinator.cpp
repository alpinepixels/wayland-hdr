/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTargetCoordinator.h"

#include <limits>
#include <utility>

namespace KODI::VIDEO
{

PresentationTargetCoordinatorSnapshot PresentationTargetCoordinator::Snapshot() const
{
  return {m_preparing, m_active, m_retiring, m_terminal};
}

std::optional<PresentationTargetGeneration> PresentationTargetCoordinator::AllocateGeneration()
{
  if (m_lastGeneration == std::numeric_limits<std::uint64_t>::max())
    return std::nullopt;

  return PresentationTargetGeneration{++m_lastGeneration};
}

std::optional<PresentationTargetGeneration> PresentationTargetCoordinator::BeginPreparing(
    const PresentationTargetIdentity& identity)
{
  if (!identity.IsValid() || m_preparing)
    return std::nullopt;

  const auto generation = AllocateGeneration();
  if (!generation)
    return std::nullopt;

  m_preparing = PresentationTargetInstance{
      identity, *generation, PresentationTargetLifecycle::PREPARING};
  return generation;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::Activate(
    PresentationTargetGeneration generation)
{
  if (!generation.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (m_terminal && m_terminal->generation == generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!m_preparing || m_preparing->generation != generation)
    return m_preparing ? PresentationTargetCoordinatorResult::STALE_GENERATION
                       : PresentationTargetCoordinatorResult::INVALID_STATE;
  if (m_active)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;

  auto instance = std::move(*m_preparing);
  m_preparing.reset();
  instance.lifecycle = PresentationTargetLifecycle::ACTIVE;
  m_active = std::move(instance);
  return PresentationTargetCoordinatorResult::ACCEPTED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::BeginRetirement(
    PresentationTargetGeneration generation)
{
  if (!generation.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (m_terminal && m_terminal->generation == generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;
  if (!m_active || m_active->generation != generation)
    return m_active ? PresentationTargetCoordinatorResult::STALE_GENERATION
                    : PresentationTargetCoordinatorResult::INVALID_STATE;
  if (m_retiring)
    return PresentationTargetCoordinatorResult::SLOT_OCCUPIED;

  auto instance = std::move(*m_active);
  m_active.reset();
  instance.lifecycle = PresentationTargetLifecycle::RETIRING;
  m_retiring = std::move(instance);
  return PresentationTargetCoordinatorResult::ACCEPTED;
}

PresentationTargetCoordinatorResult PresentationTargetCoordinator::MarkTerminal(
    PresentationTargetGeneration generation)
{
  if (!generation.IsValid())
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  if (m_preparing && m_preparing->generation == generation)
  {
    auto instance = std::move(*m_preparing);
    m_preparing.reset();
    instance.lifecycle = PresentationTargetLifecycle::TERMINAL;
    m_terminal = std::move(instance);
    return PresentationTargetCoordinatorResult::ACCEPTED;
  }

  if (m_retiring && m_retiring->generation == generation)
  {
    auto instance = std::move(*m_retiring);
    m_retiring.reset();
    instance.lifecycle = PresentationTargetLifecycle::TERMINAL;
    m_terminal = std::move(instance);
    return PresentationTargetCoordinatorResult::ACCEPTED;
  }

  if (m_active && m_active->generation == generation)
    return PresentationTargetCoordinatorResult::INVALID_STATE;

  if (m_terminal && m_terminal->generation == generation)
    return PresentationTargetCoordinatorResult::STALE_GENERATION;

  return PresentationTargetCoordinatorResult::STALE_GENERATION;
}

void PresentationTargetCoordinator::Reset()
{
  m_preparing.reset();
  m_active.reset();
  m_retiring.reset();
  m_terminal.reset();
}

} // namespace KODI::VIDEO
