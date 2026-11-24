/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "RendererSlots.h"

#include "LibplaceboFrameImporter.h"

#include <algorithm>
#include <limits>
#include <memory>

#include "utils/log.h"

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
template<typename Resources>
auto FindResource(Resources& resources, const PresentationResourceLease& lease)
{
  return std::find_if(resources.begin(), resources.end(),
                      [&lease](const auto& resource) { return resource.lease == lease; });
}

bool SamePresentationIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

bool SameResourceSet(const PresentationResourceSet& left, const PresentationResourceSet& right)
{
  return SamePresentationIdentity(left.presentationIdentity, right.presentationIdentity) &&
         left.primary == right.primary && left.auxiliaryResources == right.auxiliaryResources;
}

bool IsCurrentLayeredResourceSet(const PresentationResourceSet& resources)
{
  return resources.IsStructurallyValid() && resources.auxiliaryResources.size() == 1 &&
         resources.auxiliaryResources.front().role == PresentationResourceRole::ENHANCEMENT_LAYER;
}
} // namespace

LibplaceboImportedResourceBorrow::LibplaceboImportedResourceBorrow(
    LibplaceboImportedResourceBorrow&& other) noexcept
  : m_slots(other.m_slots),
    m_slot(other.m_slot),
    m_presentation(other.m_presentation),
    m_resource(std::move(other.m_resource)),
    m_context(other.m_context),
    m_bundle(other.m_bundle)
{
  other.m_slots = nullptr;
  other.m_bundle = nullptr;
}

LibplaceboImportedResourceBorrow& LibplaceboImportedResourceBorrow::operator=(
    LibplaceboImportedResourceBorrow&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_slots = other.m_slots;
    m_slot = other.m_slot;
    m_presentation = other.m_presentation;
    m_resource = std::move(other.m_resource);
    m_context = other.m_context;
    m_bundle = other.m_bundle;
    other.m_slots = nullptr;
    other.m_bundle = nullptr;
  }
  return *this;
}

LibplaceboImportedResourceBorrow::~LibplaceboImportedResourceBorrow()
{
  Reset();
}

void LibplaceboImportedResourceBorrow::Reset()
{
  if (m_slots != nullptr && m_bundle != nullptr)
    m_slots->ReleaseImportedResourceBorrow(m_slot, m_presentation, m_resource, m_context, m_bundle);
  m_slots = nullptr;
  m_bundle = nullptr;
}

CLibplaceboRendererSlots::CLibplaceboRendererSlots(std::size_t slotCount) : m_slots(slotCount)
{
}

RendererSlotAcquireResult CLibplaceboRendererSlots::ReserveCurrentExecution(
    const PresentationResourceSet& resources, const GraphicsExecutionContextIdentity& context)
{
  return resources.IsSinglePrimary()
             ? Reserve(resources, context)
             : RendererSlotAcquireResult{RendererSlotAcquireStatus::UNSUPPORTED_RESOURCE_SET, {}};
}

RendererSlotAcquireResult CLibplaceboRendererSlots::ReserveCurrentLayeredExecution(
    const PresentationResourceSet& resources, const GraphicsExecutionContextIdentity& context)
{
  return IsCurrentLayeredResourceSet(resources)
             ? Reserve(resources, context)
             : RendererSlotAcquireResult{RendererSlotAcquireStatus::UNSUPPORTED_RESOURCE_SET, {}};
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

  std::vector<RendererSlotResourceState> states;
  states.reserve(resources.auxiliaryResources.size() + 1);
  states.push_back({resources.primary,
                    RendererResourceLifecycleState::NOT_IMPORTED,
                    {},
                    {},
                    nullptr,
                    0,
                    false,
                    false,
                    std::nullopt});
  for (const auto& resource : resources.auxiliaryResources)
    states.push_back({resource, RendererResourceLifecycleState::NOT_IMPORTED, {}, {}, nullptr, 0,
                      false, false, std::nullopt});
  auto resourcesCopy = resources;

  std::lock_guard lock(m_mutex);
  bool exhausted{false};
  for (std::size_t index = 0; index < m_slots.size(); ++index)
  {
    auto& record = m_slots[index];
    if (record.state != RendererSlotLifecycleState::FREE)
      continue;
    if (record.lastGeneration == std::numeric_limits<uint64_t>::max())
    {
      exhausted = true;
      continue;
    }

    const RendererSlotHandle handle{index, ++record.lastGeneration};
    record.state = RendererSlotLifecycleState::OCCUPIED;
    record.occupancy.emplace(RendererSlotRecord::RendererSlotOccupancy{
        handle, RendererSlotLifecycleState::OCCUPIED, resources.presentationIdentity,
        std::move(resourcesCopy), context, 0.0, 0.0, std::move(states), {}, {}});
    return {RendererSlotAcquireStatus::ACCEPTED, handle};
  }
  return {exhausted ? RendererSlotAcquireStatus::GENERATION_EXHAUSTED
                    : RendererSlotAcquireStatus::NO_FREE_SLOT,
          {}};
}

RendererSlotTransitionStatus CLibplaceboRendererSlots::Retire(
    const RendererSlotHandle& handle, const GraphicsExecutionContextIdentity& context)
{
  std::lock_guard lock(m_mutex);
  auto* record = FindExactSlot(handle);
  if (!record)
    return RendererSlotTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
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
    if (resource.state == RendererResourceLifecycleState::NOT_IMPORTED ||
        resource.state == RendererResourceLifecycleState::IMPORTED)
    {
      resource.state = RendererResourceLifecycleState::RETIRING;
      resource.retirementRequested = true;
    }
  }
  return RendererSlotTransitionStatus::ACCEPTED;
}

RendererSlotImportStatus CLibplaceboRendererSlots::AttachImportedResource(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context,
    LibplaceboImportedResourceBundle& imported,
    ILibplaceboFrameImporter& importer,
    const LibplaceboBackendSnapshot& backend)
{
  const auto status = TryAttachImportedResource(handle, resource, context, imported, importer, backend);
  if (status == RendererSlotImportStatus::ACCEPTED)
    return status;

  // Keep ownership with the caller if the exact importer cannot yet retire the candidate.
  // Provisional handoff callers use TryAttachImportedResource directly and return rejected
  // candidates to their graph owner for retryable retirement.
  if (!backend.IsReady() || imported.executionContext != backend.executionContext)
    return status;
  if (imported.HasValidPlanes() &&
      importer.Retire(imported, backend) != LibplaceboOperationStatus::SUCCESS)
    return RendererSlotImportStatus::BACKEND_ERROR;
  return status;
}

RendererSlotImportStatus CLibplaceboRendererSlots::TryAttachImportedResource(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context,
    LibplaceboImportedResourceBundle& imported,
    ILibplaceboFrameImporter& importer,
    const LibplaceboBackendSnapshot& backend)
{
  // This method never retires a candidate. On every rejection it stays with the caller for exact
  // owner-controlled containment, rather than being destroyed or handed to a replacement GPU.
  if (!backend.IsReady() || imported.executionContext != backend.executionContext)
    return RendererSlotImportStatus::STALE_CONTEXT;
  const auto retirementImporterKind = importer.Kind();
  RendererSlotImportStatus rejection = RendererSlotImportStatus::ACCEPTED;
  {
    std::lock_guard lock(m_mutex);
    auto* record = FindExactSlot(handle);
    if (!record)
      rejection = RendererSlotImportStatus::STALE_SLOT;
    else
    {
      auto& slot = *record->occupancy;
      if (slot.executionContext != context || backend.executionContext != context)
        rejection = RendererSlotImportStatus::STALE_CONTEXT;
      else if (record->state != RendererSlotLifecycleState::OCCUPIED)
        rejection = RendererSlotImportStatus::INVALID_STATE;
      else if (!imported.IsStructurallyValid() || !imported.HasValidPlanes() ||
               imported.resource != resource || imported.executionContext != context)
        rejection = RendererSlotImportStatus::INVALID_IMPORTED_RESOURCE;
      else
      {
        auto it = FindResource(slot.resourceStates, resource);
        if (it == slot.resourceStates.end())
          rejection = RendererSlotImportStatus::STALE_RESOURCE;
        else if (it->state != RendererResourceLifecycleState::NOT_IMPORTED || it->imported)
          rejection = RendererSlotImportStatus::INVALID_STATE;
        else
        {
          try
          {
            auto candidate =
                std::make_unique<LibplaceboImportedResourceBundle>(std::move(imported));
            it->retirementImporterKind = retirementImporterKind;
            it->imported = std::move(candidate);
            it->state = RendererResourceLifecycleState::IMPORTED;
          }
          catch (...)
          {
            rejection = RendererSlotImportStatus::BACKEND_ERROR;
          }
        }
      }
    }
  }
  return rejection;
}

RendererSlotStageStatus CLibplaceboRendererSlots::StageSubmission(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context,
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution)
{
  auto staged = std::make_shared<RendererSlotStagedSubmission>();
  auto pictureCopy = std::make_unique<VideoPicture>();
  pictureCopy->CopyRef(picture);
  staged->picture = std::move(pictureCopy);
  staged->execution = execution;
  staged->primary = resource;

  std::lock_guard lock(m_mutex);
  auto* record = FindExactSlot(handle);
  if (!record)
    return RendererSlotStageStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != context)
    return RendererSlotStageStatus::STALE_CONTEXT;
  if (record->state != RendererSlotLifecycleState::OCCUPIED || slot.stagedSubmission)
    return RendererSlotStageStatus::INVALID_STATE;
  const auto* identity = execution.Identity();
  const auto* executionHandle = execution.Handle();
  if (slot.resources.primary != resource || identity == nullptr || executionHandle == nullptr ||
      picture.identity.epoch != slot.presentationIdentity.epoch ||
      picture.identity.sequence != slot.presentationIdentity.sequence ||
      picture.identity.timelineGeneration != slot.presentationIdentity.timelineGeneration ||
      identity->epoch != slot.presentationIdentity.epoch ||
      identity->sequence != slot.presentationIdentity.sequence ||
      identity->timelineGeneration != slot.presentationIdentity.timelineGeneration ||
      *executionHandle != *resource.primaryHandle)
  {
    return RendererSlotStageStatus::STALE_RESOURCE;
  }
  // Q2C.1A: decoder staging and renderer execution authority have different
  // lifetimes. The staged VideoPicture may be released immediately after
  // successful import, while exact qualified execution remains valid for the
  // occupied renderer slot until retirement/terminal release.
  slot.retainedExecution = execution;
  slot.pts = picture.pts;
  slot.dts = picture.dts;
  slot.stagedSubmission = std::move(staged);
  return RendererSlotStageStatus::ACCEPTED;
}

RendererSlotStageStatus CLibplaceboRendererSlots::StageLayeredSubmission(
    const RendererSlotHandle& handle,
    const GraphicsExecutionContextIdentity& context,
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution,
    QualifiedLayeredPresentationResources layeredResources)
{
  if (!layeredResources.SourceInputs().IsStructurallyValid() ||
      !layeredResources.SourceInputs().HasEnhancement() ||
      !IsCurrentLayeredResourceSet(layeredResources.Resources()))
  {
    return RendererSlotStageStatus::STALE_RESOURCE;
  }
  const auto qualifiedResources = layeredResources.Resources();

  auto staged = std::make_shared<RendererSlotStagedSubmission>();
  auto pictureCopy = std::make_unique<VideoPicture>();
  pictureCopy->CopyRef(picture);
  staged->picture = std::move(pictureCopy);
  staged->execution = execution;
  staged->primary = layeredResources.Resources().primary;
  staged->layeredResources.emplace(std::move(layeredResources));

  std::lock_guard lock(m_mutex);
  auto* record = FindExactSlot(handle);
  if (!record)
    return RendererSlotStageStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != context)
    return RendererSlotStageStatus::STALE_CONTEXT;
  if (record->state != RendererSlotLifecycleState::OCCUPIED || slot.stagedSubmission ||
      !SameResourceSet(slot.resources, qualifiedResources))
  {
    return RendererSlotStageStatus::INVALID_STATE;
  }

  const auto* identity = execution.Identity();
  const auto* executionHandle = execution.Handle();
  const auto& sourceInputs = staged->layeredResources->SourceInputs();
  const auto& enhancement = execution.contributors.enhancement;
  if (identity == nullptr || executionHandle == nullptr || !enhancement ||
      !sourceInputs.EnhancementIdentity() ||
      enhancement->identity != *sourceInputs.EnhancementIdentity() ||
      enhancement->decoderEpoch != sourceInputs.EnhancementDecoderEpoch() ||
      execution.contributors.primary != sourceInputs.PrimaryIdentity() ||
      picture.identity.epoch != slot.presentationIdentity.epoch ||
      picture.identity.sequence != slot.presentationIdentity.sequence ||
      picture.identity.timelineGeneration != slot.presentationIdentity.timelineGeneration ||
      identity->epoch != slot.presentationIdentity.epoch ||
      identity->sequence != slot.presentationIdentity.sequence ||
      identity->timelineGeneration != slot.presentationIdentity.timelineGeneration ||
      *executionHandle != *slot.resources.primary.primaryHandle)
  {
    return RendererSlotStageStatus::STALE_RESOURCE;
  }

  slot.retainedExecution = execution;
  slot.pts = picture.pts;
  slot.dts = picture.dts;
  slot.stagedSubmission = std::move(staged);
  return RendererSlotStageStatus::ACCEPTED;
}

std::shared_ptr<const RendererSlotStagedSubmission> CLibplaceboRendererSlots::FindStagedSubmission(
    const RenderFrameHandle& presentationHandle,
    const GraphicsExecutionContextIdentity& context,
    RendererSlotHandle* slotHandle) const
{
  std::lock_guard lock(m_mutex);
  for (const auto& record : m_slots)
  {
    if (record.state != RendererSlotLifecycleState::OCCUPIED || !record.occupancy)
      continue;
    const auto& slot = *record.occupancy;
    if (slot.executionContext != context || !slot.stagedSubmission ||
        slot.resources.primary.primaryHandle != presentationHandle)
      continue;
    if (slotHandle)
      *slotHandle = slot.handle;
    return slot.stagedSubmission;
  }
  return {};
}

std::optional<KODI::VIDEO::QualifiedVideoExecution>
CLibplaceboRendererSlots::FindRetainedExecution(
    const RenderFrameHandle& presentationHandle,
    const GraphicsExecutionContextIdentity& context,
    RendererSlotHandle* slotHandle) const
{
  std::lock_guard lock(m_mutex);
  for (const auto& record : m_slots)
  {
    if (record.state != RendererSlotLifecycleState::OCCUPIED || !record.occupancy)
      continue;

    const auto& slot = *record.occupancy;
    if (slot.executionContext != context || !slot.retainedExecution ||
        slot.resources.primary.primaryHandle != presentationHandle)
    {
      continue;
    }

    const auto* identity = slot.retainedExecution->Identity();
    const auto* executionHandle = slot.retainedExecution->Handle();

    // Retained execution is renderer-work authority, so fail closed if its
    // exact presentation tuple no longer matches the slot that owns it.
    if (!slot.retainedExecution->IsGenerationQualified() || identity == nullptr ||
        executionHandle == nullptr || *executionHandle != presentationHandle ||
        identity->epoch != slot.presentationIdentity.epoch ||
        identity->sequence != slot.presentationIdentity.sequence ||
        identity->timelineGeneration != slot.presentationIdentity.timelineGeneration)
    {
      continue;
    }

    if (slotHandle)
      *slotHandle = slot.handle;

    return slot.retainedExecution;
  }

  return std::nullopt;
}

std::optional<RendererSlotHandle> CLibplaceboRendererSlots::FindSlotForPresentation(
    const RenderFrameHandle& presentationHandle,
    const GraphicsExecutionContextIdentity& context) const
{
  std::lock_guard lock(m_mutex);
  for (const auto& record : m_slots)
  {
    if (!record.occupancy || record.state == RendererSlotLifecycleState::FREE)
      continue;
    const auto& slot = *record.occupancy;
    if (slot.executionContext == context && slot.resources.primary.primaryHandle == presentationHandle)
      return slot.handle;
  }
  return std::nullopt;
}

std::vector<RendererSlotHandle> CLibplaceboRendererSlots::FindSlotsForPresentation(
    const RenderFrameHandle& presentationHandle,
    const GraphicsExecutionContextIdentity& context) const
{
  std::lock_guard lock(m_mutex);
  std::vector<RendererSlotHandle> handles;
  for (const auto& record : m_slots)
  {
    if (!record.occupancy || record.state == RendererSlotLifecycleState::FREE)
      continue;
    const auto& slot = *record.occupancy;
    if (slot.executionContext == context &&
        slot.resources.primary.primaryHandle == presentationHandle)
      handles.push_back(slot.handle);
  }
  return handles;
}

void CLibplaceboRendererSlots::ClearStagedSubmission(
    const RendererSlotHandle& handle, const GraphicsExecutionContextIdentity& context)
{
  std::shared_ptr<const RendererSlotStagedSubmission> released;
  {
    std::lock_guard lock(m_mutex);
    auto* record = FindExactSlot(handle);
    if (record && record->occupancy && record->occupancy->executionContext == context)
      released = std::move(record->occupancy->stagedSubmission);
  }
}

RendererSlotTransitionStatus CLibplaceboRendererSlots::TerminalizeResource(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context)
{
  std::optional<RendererSlotRecord::RendererSlotOccupancy> released;
  {
    std::lock_guard lock(m_mutex);
    auto* record = FindExactSlot(handle);
    if (!record)
      return RendererSlotTransitionStatus::STALE_SLOT;
    auto& slot = *record->occupancy;
    if (slot.executionContext != context)
      return RendererSlotTransitionStatus::STALE_CONTEXT;
    if (record->state != RendererSlotLifecycleState::RETIRING)
      return RendererSlotTransitionStatus::INVALID_STATE;
    auto it = FindResource(slot.resourceStates, resource);
    if (it == slot.resourceStates.end())
      return RendererSlotTransitionStatus::INVALID_RESOURCE;
    if (it->state == RendererResourceLifecycleState::TERMINAL)
      return RendererSlotTransitionStatus::ALREADY_TERMINAL;
    if (it->state != RendererResourceLifecycleState::RETIRING)
      return RendererSlotTransitionStatus::INVALID_STATE;
    if (!AllOutstandingWorkTerminal(*it))
      return RendererSlotTransitionStatus::PENDING_COMPLETION;
    if (it->activeBorrows != 0)
      return RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW;
    if (it->imported || it->externalRetirementInProgress)
      return RendererSlotTransitionStatus::PENDING_IMPORTED_RESOURCE;
    it->state = RendererResourceLifecycleState::TERMINAL;
    if (AllResourcesTerminal(slot))
      released = ReturnSlotToFree(*record);
  }
  return RendererSlotTransitionStatus::ACCEPTED;
}

RendererSlotTransitionStatus CLibplaceboRendererSlots::RetireImportedResource(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const LibplaceboBackendSnapshot& backend,
    ILibplaceboFrameImporter& importer)
{
  LibplaceboImportedResourceBundle* bundle{};
  {
    std::lock_guard lock(m_mutex);
    auto* record = FindExactSlot(handle);
    if (!record)
      return RendererSlotTransitionStatus::STALE_SLOT;
    auto& slot = *record->occupancy;
    if (!backend.IsReady() || slot.executionContext != backend.executionContext)
      return RendererSlotTransitionStatus::STALE_CONTEXT;
    if (record->state != RendererSlotLifecycleState::RETIRING)
      return RendererSlotTransitionStatus::INVALID_STATE;
    auto it = FindResource(slot.resourceStates, resource);
    if (it == slot.resourceStates.end())
      return RendererSlotTransitionStatus::INVALID_RESOURCE;
    if (it->state == RendererResourceLifecycleState::TERMINAL)
      return RendererSlotTransitionStatus::ALREADY_TERMINAL;
    if (it->state != RendererResourceLifecycleState::RETIRING || !it->imported ||
        it->externalRetirementInProgress)
      return RendererSlotTransitionStatus::INVALID_STATE;
    if (!AllOutstandingWorkTerminal(*it))
      return RendererSlotTransitionStatus::PENDING_COMPLETION;
    if (it->activeBorrows != 0)
      return RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW;
    it->externalRetirementInProgress = true;
    bundle = it->imported.get();
  }

  const auto operation = importer.Retire(*bundle, backend);
  std::unique_ptr<LibplaceboImportedResourceBundle> retiredBundle;
  std::optional<RendererSlotRecord::RendererSlotOccupancy> released;
  {
    std::lock_guard lock(m_mutex);
    auto* record = FindExactSlot(handle);
    if (!record)
      return RendererSlotTransitionStatus::STALE_SLOT;
    auto& slot = *record->occupancy;
    auto it = FindResource(slot.resourceStates, resource);
    if (it == slot.resourceStates.end() || !it->externalRetirementInProgress ||
        it->imported.get() != bundle)
      return RendererSlotTransitionStatus::INVALID_STATE;
    it->externalRetirementInProgress = false;
    if (operation != LibplaceboOperationStatus::SUCCESS)
      return RendererSlotTransitionStatus::BACKEND_ERROR;
    retiredBundle = std::move(it->imported);
    it->state = RendererResourceLifecycleState::TERMINAL;
    if (AllResourcesTerminal(slot))
      released = ReturnSlotToFree(*record);
  }
  return RendererSlotTransitionStatus::ACCEPTED;
}

RendererSlotBorrowResult CLibplaceboRendererSlots::AcquireImportedResourceBorrow(
    const RendererSlotHandle& handle,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context)
{
  std::lock_guard lock(m_mutex);
  auto* record = FindExactSlot(handle);
  if (!record)
    return {RendererSlotBorrowStatus::STALE_SLOT, std::nullopt};
  auto& slot = *record->occupancy;
  if (!SamePresentationIdentity(slot.presentationIdentity, presentation))
    return {RendererSlotBorrowStatus::STALE_PRESENTATION, std::nullopt};
  if (slot.executionContext != context)
    return {RendererSlotBorrowStatus::STALE_CONTEXT, std::nullopt};
  if (record->state == RendererSlotLifecycleState::RETIRING)
    return {RendererSlotBorrowStatus::RETIRING, std::nullopt};
  if (record->state != RendererSlotLifecycleState::OCCUPIED)
    return {RendererSlotBorrowStatus::INVALID_STATE, std::nullopt};
  auto it = FindResource(slot.resourceStates, resource);
  if (it == slot.resourceStates.end())
    return {RendererSlotBorrowStatus::STALE_RESOURCE, std::nullopt};
  if (it->state != RendererResourceLifecycleState::IMPORTED || !it->imported)
    return {RendererSlotBorrowStatus::INVALID_STATE, std::nullopt};
  if (!it->imported->IsStructurallyValid() || !it->imported->HasValidPlanes() ||
      it->imported->resource != resource || it->imported->executionContext != context ||
      !it->imported->layout.IsStructurallyValid())
    return {RendererSlotBorrowStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};

  ++it->activeBorrows;
  return {RendererSlotBorrowStatus::ACCEPTED,
          LibplaceboImportedResourceBorrow{*this, handle, presentation, resource, context,
                                           *it->imported}};
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::RegisterWorkForStructuralOwnership(
    const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context)
{
  std::lock_guard lock(m_mutex);
  if (!work.IsValid())
    return RendererWorkTransitionStatus::STALE_WORK;
  auto* record = FindExactSlot(work.slot);
  if (!record)
    return RendererWorkTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != context)
    return RendererWorkTransitionStatus::STALE_CONTEXT;
  if (record->state != RendererSlotLifecycleState::OCCUPIED)
    return RendererWorkTransitionStatus::INVALID_STATE;
  auto it = FindResource(slot.resourceStates, work.resource);
  if (it == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  if (it->state != RendererResourceLifecycleState::NOT_IMPORTED &&
      it->state != RendererResourceLifecycleState::IMPORTED)
    return RendererWorkTransitionStatus::INVALID_STATE;
  const auto existing = std::find_if(it->outstandingWork.begin(), it->outstandingWork.end(),
                                     [&work](const auto& value) { return value.work == work; });
  if (existing != it->outstandingWork.end())
    return RendererWorkTransitionStatus::ALREADY_REGISTERED;
  it->outstandingWork.push_back({context, work, RendererCompletionState::PENDING});
  return RendererWorkTransitionStatus::ACCEPTED;
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::ReconcileWorkCompletion(
    const RendererCompletionToken& completion)
{
  std::lock_guard lock(m_mutex);
  if (!completion.IsValid())
    return RendererWorkTransitionStatus::INVALID_COMPLETION;
  auto* record = FindExactSlot(completion.work.slot);
  if (!record)
    return RendererWorkTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != completion.executionContext)
    return RendererWorkTransitionStatus::STALE_CONTEXT;
  auto resource = FindResource(slot.resourceStates, completion.work.resource);
  if (resource == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  auto work =
      std::find_if(resource->outstandingWork.begin(), resource->outstandingWork.end(),
                   [&completion](const auto& value) { return value.work == completion.work; });
  if (work == resource->outstandingWork.end())
    return RendererWorkTransitionStatus::STALE_WORK;
  if (work->state == RendererCompletionState::COMPLETE)
    return RendererWorkTransitionStatus::ALREADY_REGISTERED;
  if (completion.state == RendererCompletionState::PENDING)
    return RendererWorkTransitionStatus::PENDING_COMPLETION;
  if (completion.state == RendererCompletionState::COMPLETE)
  {
    *work = completion;
    return RendererWorkTransitionStatus::ACCEPTED;
  }
  return completion.state == RendererCompletionState::STALE_CONTEXT
             ? RendererWorkTransitionStatus::STALE_CONTEXT
         : completion.state == RendererCompletionState::FAILED
             ? RendererWorkTransitionStatus::BACKEND_ERROR
             : RendererWorkTransitionStatus::INVALID_COMPLETION;
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::RegisterRenderWork(
    const RendererWorkIdentity& work,
    const RendererWorkContributors& contributors,
    const VideoPictureIdentity& presentation,
    const LibplaceboRenderTargetIdentity& target,
    const RenderTargetContentIdentity& content,
    const GraphicsExecutionContextIdentity& context)
{
  std::lock_guard lock(m_mutex);
  if (!work.IsValid() || !contributors.IsStructurallyValid() ||
      contributors.primary != work.resource || !target.IsValid() || !content.IsValid() ||
      content.target != target || content.renderedWork != work)
    return RendererWorkTransitionStatus::STALE_WORK;
  auto* record = FindExactSlot(work.slot);
  if (!record)
    return RendererWorkTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != context || target.executionContext != context)
    return RendererWorkTransitionStatus::STALE_CONTEXT;
  if (!SamePresentationIdentity(slot.presentationIdentity, presentation))
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  if (record->state != RendererSlotLifecycleState::OCCUPIED)
    return RendererWorkTransitionStatus::INVALID_STATE;
  const auto participants = contributors.All();
  std::vector<decltype(slot.resourceStates.begin())> resources;
  resources.reserve(participants.size());
  for (const auto& participant : participants)
  {
    auto resource = FindResource(slot.resourceStates, participant);
    if (resource == slot.resourceStates.end())
      return RendererWorkTransitionStatus::STALE_RESOURCE;
    if (resource->state != RendererResourceLifecycleState::IMPORTED || !resource->imported)
      return RendererWorkTransitionStatus::INVALID_STATE;
    if (std::any_of(resource->renderWork.begin(), resource->renderWork.end(),
                    [&work](const auto& value) { return value.completion.work == work; }))
      return RendererWorkTransitionStatus::ALREADY_REGISTERED;
    resources.push_back(resource);
  }

  // Every participant was validated before mutating any record. A failed
  // auxiliary admission therefore cannot leave a primary-only work issue.
  std::vector<RendererSlotResourceState::RenderWorkRecord> renderWork;
  renderWork.reserve(resources.size());
  for (std::size_t index = 0; index < resources.size(); ++index)
  {
    renderWork.push_back(
        {{context, work, RendererCompletionState::PENDING}, presentation, target, content, participants});
  }
  // Reserve all destination capacity before publishing any participant. This
  // keeps an allocation failure outside the ownership transition itself.
  for (auto resource : resources)
    resource->renderWork.reserve(resource->renderWork.size() + 1);
  for (std::size_t index = 0; index < resources.size(); ++index)
    resources[index]->renderWork.push_back(std::move(renderWork[index]));
  return RendererWorkTransitionStatus::ACCEPTED;
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::CancelRenderWork(
    const RendererWorkIdentity& work,
    const VideoPictureIdentity& presentation,
    const LibplaceboRenderTargetIdentity& target,
    const RenderTargetContentIdentity& content,
    const GraphicsExecutionContextIdentity& context)
{
  std::lock_guard lock(m_mutex);
  auto* record = FindExactSlot(work.slot);
  if (!record)
    return RendererWorkTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != context || target.executionContext != context)
    return RendererWorkTransitionStatus::STALE_CONTEXT;
  auto resource = FindResource(slot.resourceStates, work.resource);
  if (resource == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  const auto item =
      std::find_if(resource->renderWork.begin(), resource->renderWork.end(),
                   [&work, &presentation, &target, &content](const auto& value)
                   {
                     return value.completion.work == work &&
                            SamePresentationIdentity(value.presentation, presentation) &&
                            value.target == target && value.content == content;
                   });
  if (item == resource->renderWork.end())
    return RendererWorkTransitionStatus::STALE_WORK;
  if (item->completion.state != RendererCompletionState::PENDING)
    return RendererWorkTransitionStatus::INVALID_STATE;

  const auto participants = item->participants;
  if (participants.empty() || participants.front() != work.resource)
    return RendererWorkTransitionStatus::STALE_WORK;
  std::vector<decltype(slot.resourceStates.begin())> resources;
  resources.reserve(participants.size());
  for (const auto& participant : participants)
  {
    auto candidate = FindResource(slot.resourceStates, participant);
    if (candidate == slot.resourceStates.end())
      return RendererWorkTransitionStatus::STALE_RESOURCE;
    const auto candidateWork = std::find_if(
        candidate->renderWork.begin(), candidate->renderWork.end(),
        [&work, &presentation, &target, &content, &participants](const auto& value)
        {
          return value.completion.work == work &&
                 SamePresentationIdentity(value.presentation, presentation) && value.target == target &&
                 value.content == content && value.participants == participants;
        });
    if (candidateWork == candidate->renderWork.end())
      return RendererWorkTransitionStatus::STALE_WORK;
    if (candidateWork->completion.state != RendererCompletionState::PENDING)
      return RendererWorkTransitionStatus::INVALID_STATE;
    resources.push_back(candidate);
  }

  // All participant records are still the same pending issue. Erase only
  // after that proof, so cancellation cannot strand an auxiliary lifetime.
  for (auto candidate : resources)
  {
    const auto candidateWork = std::find_if(
        candidate->renderWork.begin(), candidate->renderWork.end(),
        [&work, &presentation, &target, &content, &participants](const auto& value)
        {
          return value.completion.work == work &&
                 SamePresentationIdentity(value.presentation, presentation) && value.target == target &&
                 value.content == content && value.participants == participants;
        });
    candidate->renderWork.erase(candidateWork);
  }
  return RendererWorkTransitionStatus::ACCEPTED;
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::ReconcileRenderWork(
    const RendererCompletionToken& completion,
    const VideoPictureIdentity& presentation,
    const LibplaceboRenderTargetIdentity& target,
    const RenderTargetContentIdentity& content)
{
  std::lock_guard lock(m_mutex);
  if (!completion.IsValid() || !content.IsValid() || content.target != target ||
      content.renderedWork != completion.work)
    return RendererWorkTransitionStatus::INVALID_COMPLETION;
  auto* record = FindExactSlot(completion.work.slot);
  if (!record)
    return RendererWorkTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != completion.executionContext ||
      target.executionContext != completion.executionContext)
    return RendererWorkTransitionStatus::STALE_CONTEXT;
  auto resource = FindResource(slot.resourceStates, completion.work.resource);
  if (resource == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  const auto item =
      std::find_if(resource->renderWork.begin(), resource->renderWork.end(),
                   [&completion, &presentation, &target, &content](const auto& value)
                   {
                     return value.completion.work == completion.work &&
                            SamePresentationIdentity(value.presentation, presentation) &&
                            value.target == target && value.content == content;
                   });
  if (item == resource->renderWork.end())
    return RendererWorkTransitionStatus::STALE_WORK;
  if (item->completion.state == RendererCompletionState::COMPLETE)
    return RendererWorkTransitionStatus::ALREADY_REGISTERED;
  if (completion.state == RendererCompletionState::COMPLETE)
  {
    const auto participants = item->participants;
    if (participants.empty() || participants.front() != completion.work.resource)
      return RendererWorkTransitionStatus::STALE_WORK;
    std::vector<decltype(slot.resourceStates.begin())> resources;
    resources.reserve(participants.size());
    for (const auto& participant : participants)
    {
      auto candidate = FindResource(slot.resourceStates, participant);
      if (candidate == slot.resourceStates.end())
        return RendererWorkTransitionStatus::STALE_RESOURCE;
      const auto candidateWork = std::find_if(
          candidate->renderWork.begin(), candidate->renderWork.end(),
          [&completion, &presentation, &target, &content, &participants](const auto& value)
          {
            return value.completion.work == completion.work &&
                   SamePresentationIdentity(value.presentation, presentation) && value.target == target &&
                   value.content == content && value.participants == participants;
          });
      if (candidateWork == candidate->renderWork.end())
        return RendererWorkTransitionStatus::STALE_WORK;
      if (candidateWork->completion.state != RendererCompletionState::PENDING)
        return RendererWorkTransitionStatus::INVALID_STATE;
      resources.push_back(candidate);
    }

    // Completion is evidence for this one exact issue. Apply it to every
    // resource that exact issue consumed, never merely the primary record.
    for (auto candidate : resources)
    {
      const auto candidateWork = std::find_if(
          candidate->renderWork.begin(), candidate->renderWork.end(),
          [&completion, &presentation, &target, &content, &participants](const auto& value)
          {
            return value.completion.work == completion.work &&
                   SamePresentationIdentity(value.presentation, presentation) && value.target == target &&
                   value.content == content && value.participants == participants;
          });
      candidateWork->completion = completion;
    }
    return RendererWorkTransitionStatus::ACCEPTED;
  }
  return completion.state == RendererCompletionState::PENDING
             ? RendererWorkTransitionStatus::PENDING_COMPLETION
         : completion.state == RendererCompletionState::STALE_CONTEXT
             ? RendererWorkTransitionStatus::STALE_CONTEXT
             : RendererWorkTransitionStatus::BACKEND_ERROR;
}

std::optional<RendererSlotSnapshot> CLibplaceboRendererSlots::Snapshot(
    const RendererSlotHandle& handle) const
{
  std::lock_guard lock(m_mutex);
  const auto* record = FindExactSlot(handle);
  return record ? std::optional<RendererSlotSnapshot>{MakeSnapshot(*record->occupancy)}
                : std::nullopt;
}

std::vector<RendererSlotSnapshot> CLibplaceboRendererSlots::Snapshots() const
{
  std::lock_guard lock(m_mutex);
  std::vector<RendererSlotSnapshot> snapshots;
  snapshots.reserve(m_slots.size());

  for (const auto& record : m_slots)
  {
    if (record.state == RendererSlotLifecycleState::FREE || !record.occupancy)
      continue;

    snapshots.emplace_back(MakeSnapshot(*record.occupancy));
  }

  return snapshots;
}

RendererSlotShutdownStatus CLibplaceboRendererSlots::Shutdown()
{
  std::vector<std::optional<RendererSlotRecord::RendererSlotOccupancy>> released;
  released.reserve(m_slots.size());
  std::lock_guard lock(m_mutex);
  bool pending{false};
  for (auto& record : m_slots)
  {
    if (record.state == RendererSlotLifecycleState::FREE || !record.occupancy)
      continue;
    auto& slot = *record.occupancy;
    if (record.state == RendererSlotLifecycleState::OCCUPIED)
    {
      record.state = RendererSlotLifecycleState::RETIRING;
      slot.state = RendererSlotLifecycleState::RETIRING;
      for (auto& resource : slot.resourceStates)
      {
        if (resource.state == RendererResourceLifecycleState::NOT_IMPORTED ||
            resource.state == RendererResourceLifecycleState::IMPORTED)
        {
          resource.state = RendererResourceLifecycleState::RETIRING;
          resource.retirementRequested = true;
        }
      }
    }
    for (auto& resource : slot.resourceStates)
    {
      if (resource.state == RendererResourceLifecycleState::TERMINAL)
        continue;
      if (!AllOutstandingWorkTerminal(resource) || resource.imported ||
          resource.externalRetirementInProgress || resource.activeBorrows != 0)
      {
        pending = true;
        continue;
      }
      resource.state = RendererResourceLifecycleState::TERMINAL;
    }
    if (AllResourcesTerminal(slot))
      released.emplace_back(ReturnSlotToFree(record));
  }
  return pending ? RendererSlotShutdownStatus::PENDING_COMPLETION
                 : RendererSlotShutdownStatus::QUIESCENT;
}

CLibplaceboRendererSlots::RendererSlotRecord* CLibplaceboRendererSlots::FindExactSlot(
    const RendererSlotHandle& handle)
{
  if (!handle.IsValid() || handle.index >= m_slots.size())
    return nullptr;
  auto& record = m_slots[handle.index];
  return record.state == RendererSlotLifecycleState::FREE || !record.occupancy ||
                 record.occupancy->handle != handle
             ? nullptr
             : &record;
}

const CLibplaceboRendererSlots::RendererSlotRecord* CLibplaceboRendererSlots::FindExactSlot(
    const RendererSlotHandle& handle) const
{
  if (!handle.IsValid() || handle.index >= m_slots.size())
    return nullptr;
  const auto& record = m_slots[handle.index];
  return record.state == RendererSlotLifecycleState::FREE || !record.occupancy ||
                 record.occupancy->handle != handle
             ? nullptr
             : &record;
}

RendererSlotSnapshot CLibplaceboRendererSlots::MakeSnapshot(
    const RendererSlotRecord::RendererSlotOccupancy& slot)
{
  RendererSlotSnapshot snapshot{
      slot.handle,           slot.state, slot.presentationIdentity, slot.resources,
      slot.executionContext, slot.pts, slot.dts, {}};
  snapshot.resourceStates.reserve(slot.resourceStates.size());
  for (const auto& resource : slot.resourceStates)
  {
    snapshot.resourceStates.push_back(
        {resource.lease, resource.state, resource.outstandingWork, resource.renderWork,
         resource.imported && !resource.externalRetirementInProgress
             ? resource.imported->images
             : std::vector<LibplaceboImportedImageDescriptor>{},
         resource.imported && !resource.externalRetirementInProgress
             ? std::optional<LibplaceboFrameImporterKind>{resource.imported->importer}
             : std::nullopt,
         resource.activeBorrows, resource.retirementRequested,
         resource.retirementImporterKind});
  }
  return snapshot;
}

bool CLibplaceboRendererSlots::AllResourcesTerminal(
    const RendererSlotRecord::RendererSlotOccupancy& slot)
{
  return std::all_of(slot.resourceStates.begin(), slot.resourceStates.end(),
                     [](const auto& resource)
                     { return resource.state == RendererResourceLifecycleState::TERMINAL; });
}

bool CLibplaceboRendererSlots::AllOutstandingWorkTerminal(const RendererSlotResourceState& resource)
{
  return std::all_of(resource.outstandingWork.begin(), resource.outstandingWork.end(),
                     [](const auto& work)
                     { return work.state == RendererCompletionState::COMPLETE; }) &&
         std::all_of(resource.renderWork.begin(), resource.renderWork.end(), [](const auto& work)
                     { return work.completion.state == RendererCompletionState::COMPLETE; });
}

void CLibplaceboRendererSlots::ReleaseImportedResourceBorrow(
    const RendererSlotHandle& handle,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboImportedResourceBundle* bundle)
{
  std::lock_guard lock(m_mutex);
  auto* record = FindExactSlot(handle);
  if (!record)
    return;
  auto& slot = *record->occupancy;
  if (!SamePresentationIdentity(slot.presentationIdentity, presentation) ||
      slot.executionContext != context)
    return;
  auto it = FindResource(slot.resourceStates, resource);
  if (it == slot.resourceStates.end() || it->imported.get() != bundle || it->activeBorrows == 0)
    return;
  --it->activeBorrows;
}

std::optional<CLibplaceboRendererSlots::RendererSlotRecord::RendererSlotOccupancy>
CLibplaceboRendererSlots::ReturnSlotToFree(RendererSlotRecord& slot)
{
  std::optional<RendererSlotRecord::RendererSlotOccupancy> released;
  released.swap(slot.occupancy);
  slot.state = RendererSlotLifecycleState::FREE;
  return released;
}

} // namespace KODI::VIDEO::LIBPLACEBO
