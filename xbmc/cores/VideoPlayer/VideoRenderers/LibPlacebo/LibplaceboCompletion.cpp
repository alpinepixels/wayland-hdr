/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboCompletion.h"
#include "utils/VulkanDiagnosticControl.h"

#include "RendererSlots.h"

#include "utils/log.h"

#include <algorithm>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
RendererCompletionReconcileStatus ToReconcileStatus(RendererCompletionProviderStatus status)
{
  switch (status)
  {
    case RendererCompletionProviderStatus::SUCCESS:
      return RendererCompletionReconcileStatus::SUCCESS;
    case RendererCompletionProviderStatus::RETRY_LATER:
      return RendererCompletionReconcileStatus::PENDING;
    case RendererCompletionProviderStatus::STALE_CONTEXT:
    case RendererCompletionProviderStatus::STALE_DOMAIN:
      return RendererCompletionReconcileStatus::STALE_CONTEXT;
    default:
      return RendererCompletionReconcileStatus::INVALID_RESULT;
  }
}

int ReconcileStatusRank(RendererCompletionReconcileStatus status)
{
  switch (status)
  {
    case RendererCompletionReconcileStatus::SUCCESS:
      return 0;
    case RendererCompletionReconcileStatus::CPU_BUSY:
      return 1;
    case RendererCompletionReconcileStatus::PENDING:
      return 2;
    case RendererCompletionReconcileStatus::CONTAINED:
      return 3;
    case RendererCompletionReconcileStatus::STALE_IDENTITY:
      return 4;
    case RendererCompletionReconcileStatus::STALE_CONTEXT:
      return 5;
    case RendererCompletionReconcileStatus::INVALID_RESULT:
      return 6;
  }
  return 6;
}

void MergeReconcileStatus(RendererCompletionReconcileResult& result,
                          RendererCompletionReconcileStatus status)
{
  if (ReconcileStatusRank(status) > ReconcileStatusRank(result.status))
    result.status = status;
}

void LogStage5FelRenderCompletion(const CLibplaceboRendererSlots& slots,
                                  const RendererCompletionToken& completion,
                                  const TargetRenderUseRecord& use)
{
  const auto snapshot = slots.Snapshot(completion.work.slot);
  if (!snapshot || !completion.work.resource.primaryHandle)
    return;

  const auto execution = slots.FindRetainedExecution(*completion.work.resource.primaryHandle,
                                                       completion.executionContext);
  if (!execution || !execution->contributors.enhancement)
    return;

  const auto enhancement = std::find_if(
      snapshot->resources.auxiliaryResources.cbegin(), snapshot->resources.auxiliaryResources.cend(),
      [](const PresentationResourceLease& resource)
      { return resource.role == PresentationResourceRole::ENHANCEMENT_LAYER; });
  if (enhancement == snapshot->resources.auxiliaryResources.cend())
    return;

  KODI_VULKAN_DIAGNOSTIC_LOGF(
      LOGDEBUG,
      "PLAYBACK-FEL gpu-complete work={} handle={} primaryIdentity={}:{}:{} primarySource={}:{} "
      "enhancementSource={}:{} decoderEpoch={} targetGeneration={} enhancementLease={}:{}",
      completion.work.workGeneration, completion.work.resource.primaryHandle->ToString(),
      use.presentation.epoch, use.presentation.sequence, use.presentation.timelineGeneration,
      execution->contributors.primary.packetSequence,
      execution->contributors.primary.timelineGeneration,
      execution->contributors.enhancement->identity.packetSequence,
      execution->contributors.enhancement->identity.timelineGeneration,
      execution->contributors.enhancement->decoderEpoch, use.content.target.targetGeneration,
      enhancement->auxiliaryIdentity ? enhancement->auxiliaryIdentity->resourceId : 0,
      enhancement->auxiliaryIdentity ? enhancement->auxiliaryIdentity->lifetimeGeneration : 0);
}
} // namespace

RendererCompletionReconcileResult CLibplaceboCompletionCoordinator::PollAndReconcile(
    IRendererCompletionProvider& provider,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboExecutionDomain& domain)
{
  return PollAndReconcile(provider, slots, [&target](const RendererWorkIdentity&) { return &target; },
                          context, domain, {});
}

RendererCompletionReconcileResult CLibplaceboCompletionCoordinator::PollAndReconcile(
    IRendererCompletionProvider& provider,
    CLibplaceboRendererSlots& slots,
    const TargetResolver& targetResolver,
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboExecutionDomain& domain)
{
  return PollAndReconcile(provider, slots, targetResolver, context, domain, {});
}

RendererCompletionReconcileResult CLibplaceboCompletionCoordinator::PollAndReconcile(
    IRendererCompletionProvider& provider,
    CLibplaceboRendererSlots& slots,
    const TargetResolver& targetResolver,
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboExecutionDomain& domain,
    const RenderCompletionObserver& observer)
{
  const auto batch = provider.Poll(context, domain);
  if (batch.status != RendererCompletionProviderStatus::SUCCESS)
    return {ToReconcileStatus(batch.status), 0, 0, 0};

  RendererCompletionReconcileResult result{RendererCompletionReconcileStatus::SUCCESS, 0, 0, 0};

  for (const auto& item : batch.results)
  {
    if (!item.IsValid() || item.reservation.executionContext != context ||
        item.reservation.executionDomain != domain)
    {
      MergeReconcileStatus(result, RendererCompletionReconcileStatus::INVALID_RESULT);
      continue;
    }

    if (item.disposition == RendererCompletionPollDisposition::PENDING)
    {
      ++result.pending;
      MergeReconcileStatus(result, RendererCompletionReconcileStatus::PENDING);
      continue;
    }

    if (item.disposition != RendererCompletionPollDisposition::COMPLETE)
    {
      ++result.contained;
      MergeReconcileStatus(result, RendererCompletionReconcileStatus::CONTAINED);
      continue;
    }

    // A provider TERMINAL reservation remains COMPLETE on every poll until
    // RemoveTerminal succeeds. Keep exact owner-application progress keyed by
    // the complete, non-reusable reservation generation so a replay retries
    // acknowledgement without replaying destructive owner transitions.
    auto progress = std::find_if(
        m_terminalProgress.begin(), m_terminalProgress.end(),
        [&item](const auto& candidate)
        { return candidate.reservation == item.reservation; });

    if (progress == m_terminalProgress.end())
    {
      m_terminalProgress.push_back(
          TerminalReconcileProgress{item.reservation, std::nullopt, false, false});
      progress = m_terminalProgress.end() - 1;
    }

    if (item.reservation.key.kind == RendererCompletionWorkKind::RENDER)
    {
      const RendererWorkIdentity& work = item.reservation.key.renderWork;
      const RendererCompletionToken completion{
          context, item.reservation.key.renderWork, RendererCompletionState::COMPLETE};

      LibplaceboRenderTargetResource* target{};

      const auto resolveTarget = [&]() -> LibplaceboRenderTargetResource*
      {
        if (target == nullptr && targetResolver)
          target = targetResolver(work);
        return target;
      };

      // Capture the exact target-side render-use identity before any owner
      // mutation. The target may later prune this record after completion.
      if (!progress->renderUse)
      {
        target = resolveTarget();
        if (target == nullptr)
        {
          MergeReconcileStatus(result, RendererCompletionReconcileStatus::STALE_IDENTITY);
          continue;
        }

        const auto renderUse = target->FindOutstandingRenderUse(completion.work, context);
        if (!renderUse)
        {
          MergeReconcileStatus(result, RendererCompletionReconcileStatus::STALE_IDENTITY);
          continue;
        }

        progress->renderUse = *renderUse;
      }

      // Slot fan-out is an exact one-way mutation. Once ACCEPTED for this
      // reservation generation, never ask the slot owner to apply it again.
      if (!progress->slotApplied)
      {
        const auto slotStatus =
            slots.ReconcileRenderWork(completion, progress->renderUse->presentation,
                                      progress->renderUse->content.target,
                                      progress->renderUse->content);

        if (slotStatus != RendererWorkTransitionStatus::ACCEPTED)
        {
          MergeReconcileStatus(result, RendererCompletionReconcileStatus::STALE_IDENTITY);
          continue;
        }
        progress->slotApplied = true;
      }

      // Target work reconciliation is independently one-way and may prune the
      // completed render-use record. Record the commit before attempting
      // provider acknowledgement.
      if (!progress->targetApplied)
      {
        target = resolveTarget();
        if (target == nullptr)
        {
          MergeReconcileStatus(result, RendererCompletionReconcileStatus::STALE_IDENTITY);
          continue;
        }

        if (target->ReconcileWork(completion) != LibplaceboRenderTargetStatus::SUCCESS)
        {
          MergeReconcileStatus(result, RendererCompletionReconcileStatus::STALE_IDENTITY);
          continue;
        }

        progress->targetApplied = true;
      }

      if (!progress->completionLogged)
      {
        LogStage5FelRenderCompletion(slots, completion, *progress->renderUse);
        progress->completionLogged = true;
      }

      if (!progress->completionObserved && observer && progress->renderUse)
      {
        target = resolveTarget();
        if (target != nullptr)
          observer(item.reservation, *target, *progress->renderUse, completion);
        progress->completionObserved = true;
      }
    }
    else if (item.reservation.key.kind == RendererCompletionWorkKind::PRESENTATION)
    {
      const RendererWorkIdentity& work = item.reservation.key.presentationUse.renderedWork;
      // ReconcilePresentationUse consumes/erases the exact target-side use.
      // Therefore replay after this point must be satisfied from this journal,
      // not by resolving and mutating the target a second time.
      if (!progress->targetApplied)
      {
        LibplaceboRenderTargetResource* target =
            targetResolver ? targetResolver(work) : nullptr;

        if (target == nullptr)
        {
          MergeReconcileStatus(result, RendererCompletionReconcileStatus::STALE_IDENTITY);
          continue;
        }

        const RendererPresentationCompletionToken completion{
            context, item.reservation.key.presentationUse, RendererCompletionState::COMPLETE};

        if (target->ReconcilePresentationUse(completion) !=
            LibplaceboRenderTargetStatus::SUCCESS)
        {
          MergeReconcileStatus(result, RendererCompletionReconcileStatus::STALE_IDENTITY);
          continue;
        }

        progress->targetApplied = true;
      }
    }
    else
    {
      MergeReconcileStatus(result, RendererCompletionReconcileStatus::INVALID_RESULT);
      continue;
    }

    // Owner fan-out is now complete exactly once. Provider acknowledgement is
    // a separate transaction edge and may legitimately require a later retry.
    // On replay, the progress record above bypasses target resolution and all
    // already-committed owner mutations.
    const auto removeStatus = provider.RemoveTerminal(item.reservation);

    if (removeStatus == RendererCompletionProviderStatus::SUCCESS)
    {
      ++result.completed;
      m_terminalProgress.erase(progress);
      continue;
    }

    const auto reconcileStatus = ToReconcileStatus(removeStatus);
    if (reconcileStatus == RendererCompletionReconcileStatus::PENDING)
      ++result.pending;

    MergeReconcileStatus(result, reconcileStatus);
  }

  if (result.status == RendererCompletionReconcileStatus::SUCCESS && result.pending != 0)
    result.status = RendererCompletionReconcileStatus::PENDING;

  return result;
}

} // namespace KODI::VIDEO::LIBPLACEBO
