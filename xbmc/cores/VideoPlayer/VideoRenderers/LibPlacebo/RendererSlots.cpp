/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "RendererSlots.h"

#include <algorithm>
#include <limits>

namespace KODI::VIDEO::LIBPLACEBO
{

CLibplaceboRendererSlots::CLibplaceboRendererSlots(std::size_t slotCount) : m_slots(slotCount)
{
}

RendererSlotAcquireResult CLibplaceboRendererSlots::ReserveCurrentExecution(
    const PresentationResourceSet& resources, const GraphicsExecutionContextIdentity& context)
{
  if (!resources.IsSinglePrimary())
    return {RendererSlotAcquireStatus::UNSUPPORTED_RESOURCE_SET, {}};

  return Reserve(resources, context);
}

RendererSlotAcquireResult CLibplaceboRendererSlots::ReserveForStructuralOwnership(
    const PresentationResourceSet& resources, const GraphicsExecutionContextIdentity& context)
{
  return Reserve(resources, context);
}

RendererSlotAcquireResult CLibplaceboRendererSlots::Reserve(
    const PresentationResourceSet& resources, const GraphicsExecutionContextIdentity& context)
{
  if (!resources.presentationIdentity.IsPresentationAdmissible())
    return {RendererSlotAcquireStatus::INVALID_PRESENTATION, {}};
  if (!resources.IsStructurallyValid())
    return {RendererSlotAcquireStatus::INVALID_RESOURCE_SET, {}};
  if (!context.IsValid())
    return {RendererSlotAcquireStatus::INVALID_CONTEXT, {}};

  bool generationExhausted{false};
  for (std::size_t index = 0; index < m_slots.size(); ++index)
  {
    RendererSlotRecord& record = m_slots[index];
    if (record.state != RendererSlotLifecycleState::FREE)
      continue;
    if (record.lastGeneration == std::numeric_limits<uint64_t>::max())
    {
      generationExhausted = true;
      continue;
    }

    const RendererSlotHandle handle{index, ++record.lastGeneration};
    std::vector<RendererSlotResourceState> resourceStates;
    resourceStates.reserve(resources.auxiliaryResources.size() + 1);
    resourceStates.push_back({resources.primary, RendererResourceLifecycleState::NOT_IMPORTED, {}});
    for (const auto& resource : resources.auxiliaryResources)
      resourceStates.push_back({resource, RendererResourceLifecycleState::NOT_IMPORTED, {}});

    record.state = RendererSlotLifecycleState::OCCUPIED;
    record.occupancy = {handle,
                        RendererSlotLifecycleState::OCCUPIED,
                        resources.presentationIdentity,
                        resources,
                        context,
                        std::move(resourceStates)};
    return {RendererSlotAcquireStatus::ACCEPTED, handle};
  }

  return {generationExhausted ? RendererSlotAcquireStatus::GENERATION_EXHAUSTED
                              : RendererSlotAcquireStatus::NO_FREE_SLOT,
          {}};
}

RendererSlotTransitionStatus CLibplaceboRendererSlots::Retire(
    const RendererSlotHandle& handle, const GraphicsExecutionContextIdentity& context)
{
  RendererSlotRecord* record = FindExactSlot(handle);
  if (record == nullptr)
    return RendererSlotTransitionStatus::STALE_SLOT;

  RendererSlotSnapshot& slot = *record->occupancy;
  if (slot.executionContext != context)
    return RendererSlotTransitionStatus::STALE_CONTEXT;
  if (record->state == RendererSlotLifecycleState::RETIRING)
    return RendererSlotTransitionStatus::ALREADY_RETIRING;
  if (record->state != RendererSlotLifecycleState::OCCUPIED)
    return RendererSlotTransitionStatus::INVALID_STATE;

  record->state = RendererSlotLifecycleState::RETIRING;
  slot.state = RendererSlotLifecycleState::RETIRING;
  for (auto& resource : slot.resourceStates)
  {
    if (resource.state == RendererResourceLifecycleState::NOT_IMPORTED)
      resource.state = RendererResourceLifecycleState::RETIRING;
  }
  return RendererSlotTransitionStatus::ACCEPTED;
}

RendererSlotTransitionStatus CLibplaceboRendererSlots::TerminalizeResource(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context)
{
  RendererSlotRecord* record = FindExactSlot(handle);
  if (record == nullptr)
    return RendererSlotTransitionStatus::STALE_SLOT;

  RendererSlotSnapshot& slot = *record->occupancy;
  if (slot.executionContext != context)
    return RendererSlotTransitionStatus::STALE_CONTEXT;
  if (record->state != RendererSlotLifecycleState::RETIRING)
    return RendererSlotTransitionStatus::INVALID_STATE;

  auto it = std::find_if(slot.resourceStates.begin(), slot.resourceStates.end(),
                         [&resource](const RendererSlotResourceState& state)
                         { return state.lease == resource; });
  if (it == slot.resourceStates.end())
    return RendererSlotTransitionStatus::INVALID_RESOURCE;
  if (it->state == RendererResourceLifecycleState::TERMINAL)
    return RendererSlotTransitionStatus::ALREADY_TERMINAL;
  if (it->state != RendererResourceLifecycleState::RETIRING)
    return RendererSlotTransitionStatus::INVALID_STATE;
  if (it->completion.state == RendererCompletionState::PENDING)
    return RendererSlotTransitionStatus::PENDING_COMPLETION;

  // S02.1 has no imported/backend resource and therefore no physical work to
  // complete. This is a terminal release of NOT_SUBMITTED work, not a forged
  // RendererCompletionState::COMPLETE result.
  it->state = RendererResourceLifecycleState::TERMINAL;

  if (AllResourcesTerminal(slot))
    ReturnSlotToFree(*record);

  return RendererSlotTransitionStatus::ACCEPTED;
}

std::optional<RendererSlotSnapshot> CLibplaceboRendererSlots::Snapshot(
    const RendererSlotHandle& handle) const
{
  const RendererSlotRecord* record = FindExactSlot(handle);
  return record != nullptr ? record->occupancy : std::nullopt;
}

RendererSlotShutdownStatus CLibplaceboRendererSlots::Shutdown()
{
  for (RendererSlotRecord& record : m_slots)
  {
    if (record.state == RendererSlotLifecycleState::FREE || !record.occupancy.has_value())
      continue;

    RendererSlotSnapshot& slot = *record.occupancy;
    if (record.state == RendererSlotLifecycleState::OCCUPIED)
    {
      record.state = RendererSlotLifecycleState::RETIRING;
      slot.state = RendererSlotLifecycleState::RETIRING;
      for (auto& resource : slot.resourceStates)
      {
        if (resource.state == RendererResourceLifecycleState::NOT_IMPORTED)
          resource.state = RendererResourceLifecycleState::RETIRING;
      }
    }

    for (auto& resource : slot.resourceStates)
    {
      if (resource.state == RendererResourceLifecycleState::TERMINAL)
        continue;
      if (resource.completion.state == RendererCompletionState::PENDING)
        return RendererSlotShutdownStatus::PENDING_COMPLETION;
      resource.state = RendererResourceLifecycleState::TERMINAL;
    }
    ReturnSlotToFree(record);
  }

  return RendererSlotShutdownStatus::QUIESCENT;
}

CLibplaceboRendererSlots::RendererSlotRecord* CLibplaceboRendererSlots::FindExactSlot(
    const RendererSlotHandle& handle)
{
  if (!handle.IsValid() || handle.index >= m_slots.size())
    return nullptr;

  RendererSlotRecord& record = m_slots[handle.index];
  if (record.state == RendererSlotLifecycleState::FREE || !record.occupancy.has_value() ||
      record.occupancy->handle != handle)
  {
    return nullptr;
  }
  return &record;
}

const CLibplaceboRendererSlots::RendererSlotRecord* CLibplaceboRendererSlots::FindExactSlot(
    const RendererSlotHandle& handle) const
{
  if (!handle.IsValid() || handle.index >= m_slots.size())
    return nullptr;

  const RendererSlotRecord& record = m_slots[handle.index];
  if (record.state == RendererSlotLifecycleState::FREE || !record.occupancy.has_value() ||
      record.occupancy->handle != handle)
  {
    return nullptr;
  }
  return &record;
}

bool CLibplaceboRendererSlots::AllResourcesTerminal(const RendererSlotSnapshot& slot)
{
  return std::all_of(slot.resourceStates.cbegin(), slot.resourceStates.cend(),
                     [](const RendererSlotResourceState& resource)
                     { return resource.state == RendererResourceLifecycleState::TERMINAL; });
}

void CLibplaceboRendererSlots::ReturnSlotToFree(RendererSlotRecord& slot)
{
  slot.occupancy.reset();
  slot.state = RendererSlotLifecycleState::FREE;
}

} // namespace KODI::VIDEO::LIBPLACEBO
