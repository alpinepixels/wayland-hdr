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
  if (!AllOutstandingWorkTerminal(*it))
    return RendererSlotTransitionStatus::PENDING_COMPLETION;

  // An empty work collection means no backend work was submitted. This does
  // not manufacture RendererCompletionState::COMPLETE for future work.
  it->state = RendererResourceLifecycleState::TERMINAL;

  if (AllResourcesTerminal(slot))
    ReturnSlotToFree(*record);

  return RendererSlotTransitionStatus::ACCEPTED;
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::RegisterWorkForStructuralOwnership(
    const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context)
{
  if (!work.IsValid())
    return RendererWorkTransitionStatus::STALE_WORK;

  RendererSlotRecord* record = FindExactSlot(work.slot);
  if (record == nullptr)
    return RendererWorkTransitionStatus::STALE_SLOT;

  RendererSlotSnapshot& slot = *record->occupancy;
  if (slot.executionContext != context)
    return RendererWorkTransitionStatus::STALE_CONTEXT;
  if (record->state != RendererSlotLifecycleState::OCCUPIED)
    return RendererWorkTransitionStatus::INVALID_STATE;

  auto resource = std::find_if(slot.resourceStates.begin(), slot.resourceStates.end(),
                               [&work](const RendererSlotResourceState& candidate)
                               { return candidate.lease == work.resource; });
  if (resource == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  if (resource->state != RendererResourceLifecycleState::NOT_IMPORTED)
    return RendererWorkTransitionStatus::INVALID_STATE;

  const auto existing = std::find_if(
      resource->outstandingWork.begin(), resource->outstandingWork.end(),
      [&work](const RendererCompletionToken& completion) { return completion.work == work; });
  if (existing != resource->outstandingWork.end())
    return RendererWorkTransitionStatus::ALREADY_REGISTERED;

  resource->outstandingWork.push_back({context, work, RendererCompletionState::PENDING});
  return RendererWorkTransitionStatus::ACCEPTED;
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::ReconcileWorkCompletion(
    const RendererCompletionToken& completion)
{
  if (!completion.IsValid())
    return RendererWorkTransitionStatus::INVALID_COMPLETION;

  RendererSlotRecord* record = FindExactSlot(completion.work.slot);
  if (record == nullptr)
    return RendererWorkTransitionStatus::STALE_SLOT;

  RendererSlotSnapshot& slot = *record->occupancy;
  if (slot.executionContext != completion.executionContext)
    return RendererWorkTransitionStatus::STALE_CONTEXT;

  auto resource = std::find_if(slot.resourceStates.begin(), slot.resourceStates.end(),
                               [&completion](const RendererSlotResourceState& candidate)
                               { return candidate.lease == completion.work.resource; });
  if (resource == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;

  auto work = std::find_if(resource->outstandingWork.begin(), resource->outstandingWork.end(),
                           [&completion](const RendererCompletionToken& candidate)
                           { return candidate.work == completion.work; });
  if (work == resource->outstandingWork.end())
    return RendererWorkTransitionStatus::STALE_WORK;
  if (work->state == RendererCompletionState::COMPLETE)
    return RendererWorkTransitionStatus::ALREADY_REGISTERED;

  switch (completion.state)
  {
    case RendererCompletionState::PENDING:
      return RendererWorkTransitionStatus::PENDING_COMPLETION;
    case RendererCompletionState::COMPLETE:
      *work = completion;
      return RendererWorkTransitionStatus::ACCEPTED;
    case RendererCompletionState::STALE_CONTEXT:
      return RendererWorkTransitionStatus::STALE_CONTEXT;
    case RendererCompletionState::FAILED:
      return RendererWorkTransitionStatus::BACKEND_ERROR;
    case RendererCompletionState::INVALID:
      return RendererWorkTransitionStatus::INVALID_COMPLETION;
  }

  return RendererWorkTransitionStatus::INVALID_COMPLETION;
}

std::optional<RendererSlotSnapshot> CLibplaceboRendererSlots::Snapshot(
    const RendererSlotHandle& handle) const
{
  const RendererSlotRecord* record = FindExactSlot(handle);
  return record != nullptr ? record->occupancy : std::nullopt;
}

RendererSlotShutdownStatus CLibplaceboRendererSlots::Shutdown()
{
  bool pendingCompletion{false};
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
      if (!AllOutstandingWorkTerminal(resource))
      {
        pendingCompletion = true;
        continue;
      }
      resource.state = RendererResourceLifecycleState::TERMINAL;
    }

    if (AllResourcesTerminal(slot))
      ReturnSlotToFree(record);
  }

  return pendingCompletion ? RendererSlotShutdownStatus::PENDING_COMPLETION
                           : RendererSlotShutdownStatus::QUIESCENT;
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

bool CLibplaceboRendererSlots::AllOutstandingWorkTerminal(
    const RendererSlotResourceState& resource)
{
  return std::all_of(resource.outstandingWork.cbegin(), resource.outstandingWork.cend(),
                     [](const RendererCompletionToken& completion)
                     { return completion.state == RendererCompletionState::COMPLETE; });
}

void CLibplaceboRendererSlots::ReturnSlotToFree(RendererSlotRecord& slot)
{
  slot.occupancy.reset();
  slot.state = RendererSlotLifecycleState::FREE;
}

} // namespace KODI::VIDEO::LIBPLACEBO
