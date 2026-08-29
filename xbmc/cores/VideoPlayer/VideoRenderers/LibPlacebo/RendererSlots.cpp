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
    std::vector<RendererSlotResourceState> states;
    states.reserve(resources.auxiliaryResources.size() + 1);
    states.push_back({resources.primary,
                      RendererResourceLifecycleState::NOT_IMPORTED,
                      {},
                      {},
                      {},
                      nullptr,
                      0,
                      false});
    for (const auto& resource : resources.auxiliaryResources)
      states.push_back(
          {resource, RendererResourceLifecycleState::NOT_IMPORTED, {}, {}, {}, nullptr, 0, false});
    record.state = RendererSlotLifecycleState::OCCUPIED;
    record.occupancy.emplace(RendererSlotRecord::RendererSlotOccupancy{
        handle, RendererSlotLifecycleState::OCCUPIED, resources.presentationIdentity, resources,
        context, 0.0, 0.0, std::move(states), {}, {}});
    return {RendererSlotAcquireStatus::ACCEPTED, handle};
  }
  return {exhausted ? RendererSlotAcquireStatus::GENERATION_EXHAUSTED
                    : RendererSlotAcquireStatus::NO_FREE_SLOT,
          {}};
}

RendererSlotTransitionStatus CLibplaceboRendererSlots::Retire(
    const RendererSlotHandle& handle, const GraphicsExecutionContextIdentity& context)
{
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
  // A candidate may only be destroyed here through the same exact backend
  // context that created it. A stale backend leaves the candidate with its
  // caller for explicit containment; this method never uses a replacement GPU.
  if (!backend.IsReady() || imported.executionContext != backend.executionContext)
    return RendererSlotImportStatus::STALE_CONTEXT;
  const auto reject = [&](RendererSlotImportStatus status)
  {
    if (importer.Retire(imported, backend) != LibplaceboOperationStatus::SUCCESS)
      return RendererSlotImportStatus::BACKEND_ERROR;
    return status;
  };
  auto* record = FindExactSlot(handle);
  if (!record)
    return reject(RendererSlotImportStatus::STALE_SLOT);
  auto& slot = *record->occupancy;
  if (slot.executionContext != context || backend.executionContext != context)
    return reject(RendererSlotImportStatus::STALE_CONTEXT);
  if (record->state != RendererSlotLifecycleState::OCCUPIED)
    return reject(RendererSlotImportStatus::INVALID_STATE);
  if (!imported.IsStructurallyValid() || !imported.HasOwnedPlanes() ||
      imported.resource != resource || imported.executionContext != context)
    return reject(RendererSlotImportStatus::INVALID_IMPORTED_RESOURCE);
  auto it = FindResource(slot.resourceStates, resource);
  if (it == slot.resourceStates.end())
    return reject(RendererSlotImportStatus::STALE_RESOURCE);
  if (it->state != RendererResourceLifecycleState::NOT_IMPORTED || it->imported)
    return reject(RendererSlotImportStatus::INVALID_STATE);
  it->imported = std::make_unique<LibplaceboImportedResourceBundle>(std::move(imported));
  it->state = RendererResourceLifecycleState::IMPORTED;
  return RendererSlotImportStatus::ACCEPTED;
}

RendererSlotStagingIssueResult CLibplaceboRendererSlots::IssuePreparedImportedResource(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context,
    IRendererCompletionProvider& completionProvider,
    ILibplaceboFrameImporter& importer,
    const LibplaceboBackendSnapshot& backend)
{
  auto* record = FindExactSlot(handle);
  if (!record)
    return {RendererSlotTransitionStatus::STALE_SLOT, false};
  if (!backend.IsReady() || backend.executionContext != context)
    return {RendererSlotTransitionStatus::STALE_CONTEXT, false};
  if (!record->occupancy || record->occupancy->executionContext != context)
    return {RendererSlotTransitionStatus::STALE_CONTEXT, false};
  if (record->state != RendererSlotLifecycleState::OCCUPIED)
    return {RendererSlotTransitionStatus::INVALID_STATE, false};

  auto& slot = *record->occupancy;
  auto it = FindResource(slot.resourceStates, resource);
  if (it == slot.resourceStates.end())
    return {RendererSlotTransitionStatus::INVALID_RESOURCE, false};
  if (it->state != RendererResourceLifecycleState::IMPORTED || !it->imported)
    return {RendererSlotTransitionStatus::INVALID_STATE, false};
  if (!it->imported->IsStructurallyValid() || !it->imported->HasOwnedPlanes() ||
      it->imported->resource != resource || it->imported->executionContext != context ||
      (it->imported->stagingCopyState != LibplaceboStagingCopyState::NOT_REQUIRED &&
       it->imported->stagingCopyState != LibplaceboStagingCopyState::PREPARED) ||
      it->stagingCompletion)
    return {RendererSlotTransitionStatus::INVALID_STATE, false};

  // Software/host imports have no staging phase. They are already ready for
  // sampling and must not consume a completion-provider reservation.
  if (it->imported->stagingCopyState == LibplaceboStagingCopyState::NOT_REQUIRED)
    return {RendererSlotTransitionStatus::ACCEPTED, false};

  const auto stagingKey = RendererCompletionKey::ImportStaging({handle, resource});
  const auto completion = completionProvider.Reserve(
      stagingKey, context, backend.executionDomain);
  if (!completion.IsAccepted())
    return {completion.status == RendererCompletionProviderStatus::STALE_CONTEXT
                    ? RendererSlotTransitionStatus::STALE_CONTEXT
                : completion.status == RendererCompletionProviderStatus::STALE_DOMAIN
                    ? RendererSlotTransitionStatus::STALE_CONTEXT
                    : RendererSlotTransitionStatus::BACKEND_ERROR,
            false};

  const auto registration =
      RegisterImportedResourceStagingWork(handle, resource, completion.reservation);
  if (registration != RendererWorkTransitionStatus::ACCEPTED)
  {
    if (completionProvider.CancelPreIssue(completion.reservation) !=
        RendererCompletionProviderStatus::SUCCESS)
      return {RendererSlotTransitionStatus::BACKEND_ERROR, false};
    return {registration == RendererWorkTransitionStatus::STALE_CONTEXT
                    ? RendererSlotTransitionStatus::STALE_CONTEXT
                : registration == RendererWorkTransitionStatus::STALE_SLOT
                    ? RendererSlotTransitionStatus::STALE_SLOT
                    : RendererSlotTransitionStatus::BACKEND_ERROR,
            false};
  }

  const auto issue = importer.IssuePrepared(*it->imported, backend);
  if (!issue.issueOccurred)
  {
    const auto cancelled =
        CancelImportedResourceStagingWork(handle, resource, completion.reservation);
    const auto providerCancelled = completionProvider.CancelPreIssue(completion.reservation);
    if (cancelled != RendererWorkTransitionStatus::ACCEPTED ||
        providerCancelled != RendererCompletionProviderStatus::SUCCESS)
      return {RendererSlotTransitionStatus::BACKEND_ERROR, false};
    return {issue.status == LibplaceboOperationStatus::STALE_CONTEXT
                    ? RendererSlotTransitionStatus::STALE_CONTEXT
                : issue.status == LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
                    ? RendererSlotTransitionStatus::STALE_CONTEXT
                    : RendererSlotTransitionStatus::BACKEND_ERROR,
            false};
  }

  const auto attached = completionProvider.AttachAfterIssue(completion.reservation);
  if (attached == RendererCompletionProviderStatus::SUCCESS)
  {
    const bool contentValid = issue.status == LibplaceboOperationStatus::SUCCESS;
    it->imported->MarkStagingCopiesTracked(contentValid);
    if (contentValid)
      return {RendererSlotTransitionStatus::ACCEPTED, true};

    return {issue.status == LibplaceboOperationStatus::STALE_CONTEXT
                    ? RendererSlotTransitionStatus::STALE_CONTEXT
                : issue.status == LibplaceboOperationStatus::BACKEND_OR_DEVICE_LOST
                    ? RendererSlotTransitionStatus::STALE_CONTEXT
                    : RendererSlotTransitionStatus::BACKEND_ERROR,
            true};
  }

  return {attached == RendererCompletionProviderStatus::STALE_CONTEXT ||
                  attached == RendererCompletionProviderStatus::STALE_DOMAIN
              ? RendererSlotTransitionStatus::STALE_CONTEXT
              : RendererSlotTransitionStatus::BACKEND_ERROR,
          true};
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::RegisterImportedResourceStagingWork(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const RendererCompletionReservation& reservation)
{
  if (!reservation.IsValid() || reservation.key.kind != RendererCompletionWorkKind::IMPORT_STAGING ||
      reservation.key.importStaging != RendererImportStagingIdentity{handle, resource})
    return RendererWorkTransitionStatus::STALE_WORK;
  auto* record = FindExactSlot(handle);
  if (!record)
    return RendererWorkTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != reservation.executionContext)
    return RendererWorkTransitionStatus::STALE_CONTEXT;
  if (record->state != RendererSlotLifecycleState::OCCUPIED)
    return RendererWorkTransitionStatus::INVALID_STATE;
  auto it = FindResource(slot.resourceStates, resource);
  if (it == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  if (it->state != RendererResourceLifecycleState::IMPORTED || !it->imported ||
      !it->imported->NeedsStagingIssue() || it->stagingCompletion)
    return RendererWorkTransitionStatus::INVALID_STATE;
  it->stagingCompletion = RendererSlotResourceState::ImportedStagingCompletionRecord{
      reservation, RendererCompletionState::PENDING};
  return RendererWorkTransitionStatus::ACCEPTED;
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::CancelImportedResourceStagingWork(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const RendererCompletionReservation& reservation)
{
  auto* record = FindExactSlot(handle);
  if (!record)
    return RendererWorkTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  auto it = FindResource(slot.resourceStates, resource);
  if (it == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  if (!it->stagingCompletion || it->stagingCompletion->reservation != reservation ||
      it->stagingCompletion->state != RendererCompletionState::PENDING)
    return RendererWorkTransitionStatus::STALE_WORK;
  it->stagingCompletion.reset();
  return RendererWorkTransitionStatus::ACCEPTED;
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::ReconcileImportedResourceStagingCompletion(
    const RendererCompletionReservation& reservation)
{
  if (!reservation.IsValid() || reservation.key.kind != RendererCompletionWorkKind::IMPORT_STAGING)
    return RendererWorkTransitionStatus::INVALID_COMPLETION;
  const auto& staging = reservation.key.importStaging;
  auto* record = FindExactSlot(staging.slot);
  if (!record)
    return RendererWorkTransitionStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != reservation.executionContext)
    return RendererWorkTransitionStatus::STALE_CONTEXT;
  auto it = FindResource(slot.resourceStates, staging.resource);
  if (it == slot.resourceStates.end())
    return RendererWorkTransitionStatus::STALE_RESOURCE;
  if (!it->stagingCompletion || it->stagingCompletion->reservation != reservation)
    return RendererWorkTransitionStatus::STALE_WORK;
  if (it->stagingCompletion->state == RendererCompletionState::COMPLETE)
    return RendererWorkTransitionStatus::ALREADY_REGISTERED;
  it->stagingCompletion->state = RendererCompletionState::COMPLETE;
  return RendererWorkTransitionStatus::ACCEPTED;
}

RendererSlotStageStatus CLibplaceboRendererSlots::StageSubmission(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context,
    const VideoPicture& picture,
    const KODI::VIDEO::QualifiedVideoExecution& execution)
{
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
  RendererSlotStagedSubmission staged;
  staged.picture = std::make_unique<VideoPicture>();
  staged.picture->CopyRef(picture);
  staged.execution = execution;
  staged.primary = resource;

  // Q2C.1A: decoder staging and renderer execution authority have different
  // lifetimes. The staged VideoPicture may be released immediately after
  // successful import, while exact qualified execution remains valid for the
  // occupied renderer slot until retirement/terminal release.
  slot.retainedExecution = execution;
  slot.pts = picture.pts;
  slot.dts = picture.dts;
  slot.stagedSubmission.emplace(std::move(staged));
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

  auto* record = FindExactSlot(handle);
  if (!record)
    return RendererSlotStageStatus::STALE_SLOT;
  auto& slot = *record->occupancy;
  if (slot.executionContext != context)
    return RendererSlotStageStatus::STALE_CONTEXT;
  if (record->state != RendererSlotLifecycleState::OCCUPIED || slot.stagedSubmission ||
      !SameResourceSet(slot.resources, layeredResources.Resources()))
  {
    return RendererSlotStageStatus::INVALID_STATE;
  }

  const auto* identity = execution.Identity();
  const auto* executionHandle = execution.Handle();
  const auto& sourceInputs = layeredResources.SourceInputs();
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

  RendererSlotStagedSubmission staged;
  staged.picture = std::make_unique<VideoPicture>();
  staged.picture->CopyRef(picture);
  staged.execution = execution;
  staged.primary = slot.resources.primary;
  staged.layeredResources.emplace(std::move(layeredResources));
  slot.retainedExecution = execution;
  slot.pts = picture.pts;
  slot.dts = picture.dts;
  slot.stagedSubmission.emplace(std::move(staged));
  return RendererSlotStageStatus::ACCEPTED;
}

const RendererSlotStagedSubmission* CLibplaceboRendererSlots::FindStagedSubmission(
    const RenderFrameHandle& presentationHandle,
    const GraphicsExecutionContextIdentity& context,
    RendererSlotHandle* slotHandle) const
{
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
    return &*slot.stagedSubmission;
  }
  return nullptr;
}

const KODI::VIDEO::QualifiedVideoExecution*
CLibplaceboRendererSlots::FindRetainedExecution(
    const RenderFrameHandle& presentationHandle,
    const GraphicsExecutionContextIdentity& context,
    RendererSlotHandle* slotHandle) const
{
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

    return &*slot.retainedExecution;
  }

  return nullptr;
}

std::optional<RendererSlotHandle> CLibplaceboRendererSlots::FindSlotForPresentation(
    const RenderFrameHandle& presentationHandle,
    const GraphicsExecutionContextIdentity& context) const
{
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

void CLibplaceboRendererSlots::ClearStagedSubmission(
    const RendererSlotHandle& handle, const GraphicsExecutionContextIdentity& context)
{
  auto* record = FindExactSlot(handle);
  if (record && record->occupancy && record->occupancy->executionContext == context)
    record->occupancy->stagedSubmission.reset();
}

RendererSlotTransitionStatus CLibplaceboRendererSlots::TerminalizeResource(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context)
{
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
  if (it->imported)
    return RendererSlotTransitionStatus::PENDING_IMPORTED_RESOURCE;
  it->state = RendererResourceLifecycleState::TERMINAL;
  if (AllResourcesTerminal(slot))
    ReturnSlotToFree(*record);
  return RendererSlotTransitionStatus::ACCEPTED;
}

RendererSlotTransitionStatus CLibplaceboRendererSlots::RetireImportedResource(
    const RendererSlotHandle& handle,
    const PresentationResourceLease& resource,
    const LibplaceboBackendSnapshot& backend,
    ILibplaceboFrameImporter& importer)
{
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
  if (it->state != RendererResourceLifecycleState::RETIRING || !it->imported)
    return RendererSlotTransitionStatus::INVALID_STATE;
  if (!AllOutstandingWorkTerminal(*it))
    return RendererSlotTransitionStatus::PENDING_COMPLETION;
  if (it->activeBorrows != 0)
    return RendererSlotTransitionStatus::PENDING_RESOURCE_BORROW;
  CLog::Log(LOGDEBUG,
            "STANDALONE-LIBPLACEBO staging-retire slot={}:{} resourceRole={} "
            "completion=terminal activeBorrows=0",
            handle.index, handle.generation, static_cast<int>(resource.role));
  if (importer.Retire(*it->imported, backend) != LibplaceboOperationStatus::SUCCESS)
    return RendererSlotTransitionStatus::BACKEND_ERROR;
  it->imported.reset();
  it->state = RendererResourceLifecycleState::TERMINAL;
  if (AllResourcesTerminal(slot))
    ReturnSlotToFree(*record);
  return RendererSlotTransitionStatus::ACCEPTED;
}

RendererSlotBorrowResult CLibplaceboRendererSlots::AcquireImportedResourceBorrow(
    const RendererSlotHandle& handle,
    const VideoPictureIdentity& presentation,
    const PresentationResourceLease& resource,
    const GraphicsExecutionContextIdentity& context)
{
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
  if (!it->imported->IsStructurallyValid() || !it->imported->HasOwnedPlanes() ||
      it->imported->resource != resource || it->imported->executionContext != context ||
      !it->imported->layout.IsStructurallyValid() || !it->imported->IsReadyForSampling())
    return {RendererSlotBorrowStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};

  ++it->activeBorrows;
  return {RendererSlotBorrowStatus::ACCEPTED,
          LibplaceboImportedResourceBorrow{*this, handle, presentation, resource, context,
                                           *it->imported}};
}

RendererWorkTransitionStatus CLibplaceboRendererSlots::RegisterWorkForStructuralOwnership(
    const RendererWorkIdentity& work, const GraphicsExecutionContextIdentity& context)
{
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
  const auto* record = FindExactSlot(handle);
  return record ? std::optional<RendererSlotSnapshot>{MakeSnapshot(*record->occupancy)}
                : std::nullopt;
}

std::vector<RendererSlotSnapshot> CLibplaceboRendererSlots::Snapshots() const
{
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
  bool pending{false};
  for (auto& record : m_slots)
  {
    if (record.state == RendererSlotLifecycleState::FREE || !record.occupancy)
      continue;
    auto& slot = *record.occupancy;
    if (record.state == RendererSlotLifecycleState::OCCUPIED)
      static_cast<void>(Retire(slot.handle, slot.executionContext));
    for (auto& resource : slot.resourceStates)
    {
      if (resource.state == RendererResourceLifecycleState::TERMINAL)
        continue;
      if (!AllOutstandingWorkTerminal(resource) || resource.imported)
      {
        pending = true;
        continue;
      }
      resource.state = RendererResourceLifecycleState::TERMINAL;
    }
    if (AllResourcesTerminal(slot))
      ReturnSlotToFree(record);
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
         resource.stagingCompletion,
         resource.imported ? resource.imported->stagingCopyState
                           : LibplaceboStagingCopyState::NOT_REQUIRED,
         resource.imported ? resource.imported->images
                           : std::vector<LibplaceboImportedImageDescriptor>{},
         resource.imported ? std::optional<LibplaceboFrameImporterKind>{resource.imported->importer}
                           : std::nullopt,
         resource.activeBorrows, resource.retirementRequested});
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
  const bool stagingTerminal = resource.stagingCompletion
                                   ? resource.stagingCompletion->state ==
                                         RendererCompletionState::COMPLETE
                               : resource.imported == nullptr ||
                                     resource.imported->stagingCopyState ==
                                         LibplaceboStagingCopyState::NOT_REQUIRED ||
                                     resource.imported->stagingCopyState ==
                                         LibplaceboStagingCopyState::PREPARED;
  return stagingTerminal &&
         std::all_of(resource.outstandingWork.begin(), resource.outstandingWork.end(),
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

void CLibplaceboRendererSlots::ReturnSlotToFree(RendererSlotRecord& slot)
{
  slot.occupancy.reset();
  slot.state = RendererSlotLifecycleState::FREE;
}

} // namespace KODI::VIDEO::LIBPLACEBO
