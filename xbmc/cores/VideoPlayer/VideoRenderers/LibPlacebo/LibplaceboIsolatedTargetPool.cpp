/* Copyright (C) 2026 Team Kodi. SPDX-License-Identifier: GPL-2.0-or-later */
#include "LibplaceboIsolatedTargetPool.h"
#include "utils/VulkanDiagnosticControl.h"

#include "utils/log.h"

#include <algorithm>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
bool SamePresentation(const VideoPictureIdentity& lhs, const VideoPictureIdentity& rhs)
{
  return lhs.epoch == rhs.epoch && lhs.sequence == rhs.sequence &&
         lhs.timelineGeneration == rhs.timelineGeneration;
}
} // namespace

IsolatedTargetReservation CLibplaceboIsolatedTargetPool::Reserve(
    const RendererSlotHandle& slot,
    const VideoPictureIdentity& presentation,
    RendererFieldRealizationIdentity field,
    const TargetFactory& factory)
{
  if (!slot.IsValid() || !presentation.IsPresentationAdmissible() || !field.IsValid() || !factory)
    return {};
  auto entry = std::find_if(m_entries.begin(), m_entries.end(),
                            [](const Entry& value) { return value.state == State::FREE; });
  if (entry == m_entries.end())
  {
    if (m_entries.size() >= m_capacity)
    {
      IsolatedTargetReservation result;
      result.status = IsolatedTargetReservationStatus::CAPACITY_EXHAUSTED;
      return result;
    }
    m_entries.emplace_back();
    entry = std::prev(m_entries.end());
  }
  if (!entry->target)
  {
    entry->target = factory();
    if (!entry->target)
    {
      IsolatedTargetReservation result;
      result.status = IsolatedTargetReservationStatus::ALLOCATION_FAILED;
      return result;
    }
    entry->targetIdentity = entry->target->Descriptor().identity;
    if (!entry->targetIdentity.IsValid())
    {
      entry->target.reset();
      IsolatedTargetReservation result;
      result.status = IsolatedTargetReservationStatus::ALLOCATION_FAILED;
      return result;
    }
  }
  entry->state = State::RESERVED;
  entry->slot = slot;
  entry->presentation = presentation;
  entry->field = field;
  entry->work.reset();
  entry->presentationSubmitted = false;
  entry->releaseRequested = false;
  entry->producerCompletionLogged = false;
  entry->presentationCompletionLogged = false;
  return {IsolatedTargetReservationStatus::ACCEPTED, entry->targetIdentity, entry->target.get(), slot,
          presentation, field};
}

void CLibplaceboIsolatedTargetPool::MarkPresentationUse(const RendererWorkIdentity& work)
{
  const auto entry = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& value)
                                  { return (value.state == State::CANDIDATE ||
                                             value.state == State::STABLE) && value.work &&
                                           *value.work == work; });
  if (entry != m_entries.end())
    entry->presentationSubmitted = true;
}

bool CLibplaceboIsolatedTargetPool::RequestRelease(const RendererWorkIdentity& work)
{
  const auto entry = std::find_if(
      m_entries.begin(), m_entries.end(), [&](const Entry& value)
      { return value.state == State::CANDIDATE && value.work && *value.work == work; });
  if (entry == m_entries.end())
    return false;
  entry->state = State::RELEASE_REQUESTED;
  return true;
}

CLibplaceboIsolatedTargetPool::Entry* CLibplaceboIsolatedTargetPool::FindReservation(
    const IsolatedTargetReservation& reservation)
{
  auto it = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& entry)
                         { return entry.state == State::RESERVED && entry.target.get() == reservation.target &&
                                  entry.targetIdentity == reservation.targetIdentity &&
                                  entry.slot == reservation.slot &&
                                  SamePresentation(entry.presentation, reservation.presentation) &&
                                  entry.field == reservation.field; });
  return it == m_entries.end() ? nullptr : &*it;
}

bool CLibplaceboIsolatedTargetPool::Commit(const IsolatedTargetReservation& reservation,
                                           const RendererWorkIdentity& work)
{
  Entry* entry = FindReservation(reservation);
  if (!entry || !work.IsValid())
    return false;
  entry->work = work;
  entry->state = State::CANDIDATE;
  KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
             "STAGE5-TARGET render work={} handle={}:{} targetGeneration={} contextGeneration={}",
             work.workGeneration, entry->slot.index, entry->slot.generation,
             entry->targetIdentity.targetGeneration,
             entry->targetIdentity.executionContext.contextGeneration);
  return true;
}

bool CLibplaceboIsolatedTargetPool::PromoteStable(const RendererWorkIdentity& work,
                                                  StableTargetPromotionPolicy policy)
{
  auto selected = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& entry)
                               { return entry.state == State::CANDIDATE && entry.work &&
                                        *entry.work == work && entry.target &&
                                        entry.target->CurrentContent() &&
                                        entry.target->CurrentContent()->identity.renderedWork == work; });
  if (selected == m_entries.end())
    return false;

  if (policy == StableTargetPromotionPolicy::REPLACE_PREVIOUS)
  {
    for (auto& entry : m_entries)
    {
      if (&entry != &*selected && entry.state == State::STABLE)
        entry.state = State::RELEASE_REQUESTED;
    }
  }
  // RETAIN_PREVIOUS is used by Vulkan's exact-source publication authority;
  // the owning renderer presentation lifetime performs explicit retirement.
  selected->state = State::STABLE;
  selected->releaseRequested = false;
  return true;
}

void CLibplaceboIsolatedTargetPool::InvalidateStable(const RendererWorkIdentity& work)
{
  const auto entry = std::find_if(m_entries.begin(), m_entries.end(), [&](const Entry& value)
                                  { return value.state == State::STABLE && value.work &&
                                           *value.work == work; });
  if (entry != m_entries.end())
    entry->state = State::RELEASE_REQUESTED;
}

void CLibplaceboIsolatedTargetPool::Cancel(const IsolatedTargetReservation& reservation)
{
  if (Entry* entry = FindReservation(reservation))
  {
    entry->state = State::FREE;
    entry->slot = {};
    entry->presentation = {};
    entry->field = {};
    entry->releaseRequested = false;
  }
}

void CLibplaceboIsolatedTargetPool::RequestRelease(const RendererSlotHandle& slot)
{
  for (auto& entry : m_entries)
    if ((entry.state == State::CANDIDATE || entry.state == State::RESERVED) && entry.slot == slot)
      entry.state = State::RELEASE_REQUESTED;
    else if (entry.state == State::STABLE && entry.slot == slot)
      entry.releaseRequested = true;
}

void CLibplaceboIsolatedTargetPool::RequestReleaseAll()
{
  for (auto& entry : m_entries)
    if (entry.state != State::FREE)
      entry.state = State::RELEASE_REQUESTED;
}

void CLibplaceboIsolatedTargetPool::Reclaim(const GraphicsExecutionContextIdentity& context)
{
  for (auto& entry : m_entries)
  {
    if (entry.state != State::RELEASE_REQUESTED || !entry.target)
      continue;
    if (const auto& content = entry.target->CurrentContent(); content &&
        content->physicalCompletion == RendererCompletionState::COMPLETE &&
        !entry.producerCompletionLogged)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
                 "STAGE5-TARGET producer-complete work={} targetGeneration={} contextGeneration={}",
                 entry.work ? entry.work->workGeneration : 0, entry.targetIdentity.targetGeneration,
                 entry.targetIdentity.executionContext.contextGeneration);
      entry.producerCompletionLogged = true;
    }
    if (entry.presentationSubmitted && entry.target->PendingPresenterUseCount() == 0 &&
        !entry.presentationCompletionLogged)
    {
      KODI_VULKAN_DIAGNOSTIC_LOGF(
          LOGDEBUG,
          "STAGE5-TARGET presentation-complete work={} targetGeneration={} contextGeneration={}",
          entry.work ? entry.work->workGeneration : 0, entry.targetIdentity.targetGeneration,
          entry.targetIdentity.executionContext.contextGeneration);
      entry.presentationCompletionLogged = true;
    }
    if (entry.target->BorrowCount() != 0 || entry.target->OutstandingUseCount() != 0)
      continue;
    if (const auto& content = entry.target->CurrentContent(); content)
    {
      if (entry.target->RetireContent(content->identity, context) != LibplaceboRenderTargetStatus::SUCCESS)
        continue;
    }
    entry.state = State::FREE;
    KODI_VULKAN_DIAGNOSTIC_LOGF(LOGDEBUG,
               "STAGE5-TARGET free previousWork={} targetGeneration={} contextGeneration={}",
               entry.work ? entry.work->workGeneration : 0, entry.targetIdentity.targetGeneration,
               entry.targetIdentity.executionContext.contextGeneration);
    entry.slot = {};
    entry.presentation = {};
    entry.field = {};
    entry.work.reset();
    entry.presentationSubmitted = false;
    entry.releaseRequested = false;
    entry.producerCompletionLogged = false;
    entry.presentationCompletionLogged = false;
  }
}

LibplaceboRenderTargetResource* CLibplaceboIsolatedTargetPool::Find(const RendererWorkIdentity& work) const
{
  const auto it = std::find_if(m_entries.cbegin(), m_entries.cend(), [&](const Entry& entry)
                               { return entry.work && *entry.work == work && entry.state != State::FREE; });
  return it == m_entries.cend() ? nullptr : it->target.get();
}

std::optional<LibplaceboRenderTargetIdentity> CLibplaceboIsolatedTargetPool::TargetIdentity(
    const RendererWorkIdentity& work) const
{
  const auto it = std::find_if(m_entries.cbegin(), m_entries.cend(), [&](const Entry& entry)
                               { return entry.work && *entry.work == work && entry.state != State::FREE; });
  return it == m_entries.cend() ? std::nullopt
                                : std::optional<LibplaceboRenderTargetIdentity>{it->targetIdentity};
}

std::optional<IsolatedTargetRepeatView> CLibplaceboIsolatedTargetPool::FindRepeatable(
    const RendererSlotHandle& slot,
    const RenderFrameHandle& frame,
    const VideoPictureIdentity& presentation,
    RendererFieldRealizationIdentity field) const
{
  const auto it = std::find_if(
      m_entries.cbegin(), m_entries.cend(),
      [&](const Entry& entry)
      {
        if ((entry.state != State::CANDIDATE && entry.state != State::STABLE) ||
            entry.releaseRequested || entry.slot != slot ||
            !SamePresentation(entry.presentation, presentation) ||
            entry.field != field || !entry.work || !entry.target ||
            !entry.target->CurrentContent())
        {
          return false;
        }

        const auto& work = *entry.work;
        const auto& content = *entry.target->CurrentContent();

        return work.IsValid() &&
               work.slot == slot &&
               work.resource.primaryHandle &&
               *work.resource.primaryHandle == frame &&
               work.fieldRealization == field &&
               content.identity.renderedWork == work &&
               SamePresentation(content.presentation, presentation);
      });

  if (it == m_entries.cend())
    return std::nullopt;

  return IsolatedTargetRepeatView{it->target.get(), *it->work, it->targetIdentity};
}

bool CLibplaceboIsolatedTargetPool::HasUnresolved() const
{
  return std::any_of(m_entries.cbegin(), m_entries.cend(), [](const Entry& entry)
                     { return entry.state != State::FREE; });
}

bool CLibplaceboIsolatedTargetPool::RetireAll(const TargetRetirer& retire)
{
  if (!retire || HasUnresolved())
    return false;
  return std::all_of(m_entries.begin(), m_entries.end(),
                     [&retire](Entry& entry)
                     {
                       return !entry.target || retire(*entry.target) ==
                                                   LibplaceboRenderTargetStatus::SUCCESS;
                     });
}

std::vector<PresentationTargetRealizationObservation>
CLibplaceboIsolatedTargetPool::ObserveRealizations(
    const PresentationTargetRealizationBinding& binding) const
{
  std::vector<PresentationTargetRealizationObservation> observations;
  for (const auto& entry : m_entries)
  {
    if (!entry.target || entry.state == State::FREE)
      continue;

    PresentationTargetRealizationLifecycle lifecycle{
        PresentationTargetRealizationLifecycle::UNKNOWN};
    switch (entry.target->Lifecycle())
    {
      case LibplaceboRenderTargetLifecycle::EMPTY:
        lifecycle = PresentationTargetRealizationLifecycle::PREPARING;
        break;
      case LibplaceboRenderTargetLifecycle::ACTIVE:
        lifecycle = PresentationTargetRealizationLifecycle::READY;
        break;
      case LibplaceboRenderTargetLifecycle::RETIRING:
        lifecycle = PresentationTargetRealizationLifecycle::RETIRING;
        break;
      case LibplaceboRenderTargetLifecycle::TERMINAL:
        lifecycle = PresentationTargetRealizationLifecycle::TERMINAL;
        break;
    }

    auto observationBinding = binding;
    observationBinding.realizationIdentity = entry.target->Descriptor().identity;
    observations.push_back(
        {observationBinding, lifecycle, lifecycle == PresentationTargetRealizationLifecycle::READY &&
                                      entry.state != State::RELEASE_REQUESTED});
  }
  return observations;
}
} // namespace KODI::VIDEO::LIBPLACEBO
