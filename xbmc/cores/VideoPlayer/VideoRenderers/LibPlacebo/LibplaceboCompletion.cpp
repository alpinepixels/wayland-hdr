/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboCompletion.h"

#include "RendererSlots.h"

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
RendererCompletionReconcileStatus ToReconcileStatus(RendererCompletionProviderStatus status)
{
  return status == RendererCompletionProviderStatus::STALE_CONTEXT ||
                 status == RendererCompletionProviderStatus::STALE_DOMAIN
             ? RendererCompletionReconcileStatus::STALE_CONTEXT
             : RendererCompletionReconcileStatus::INVALID_RESULT;
}
} // namespace

RendererCompletionReconcileResult CLibplaceboCompletionCoordinator::PollAndReconcile(
    IRendererCompletionProvider& provider,
    CLibplaceboRendererSlots& slots,
    LibplaceboRenderTargetResource& target,
    const GraphicsExecutionContextIdentity& context,
    const LibplaceboExecutionDomain& domain) const
{
  const auto batch = provider.Poll(context, domain);
  if (batch.status != RendererCompletionProviderStatus::SUCCESS)
    return {ToReconcileStatus(batch.status), 0, 0, 0};

  RendererCompletionReconcileResult result{RendererCompletionReconcileStatus::SUCCESS, 0, 0, 0};
  for (const auto& item : batch.results)
  {
    if (!item.IsValid() || item.reservation.executionContext != context ||
        item.reservation.executionDomain != domain)
      return {RendererCompletionReconcileStatus::INVALID_RESULT, result.completed, result.pending,
              result.contained};

    if (item.disposition == RendererCompletionPollDisposition::PENDING)
    {
      ++result.pending;
      continue;
    }
    if (item.disposition != RendererCompletionPollDisposition::COMPLETE)
    {
      ++result.contained;
      result.status = RendererCompletionReconcileStatus::CONTAINED;
      continue;
    }

    RendererCompletionProviderStatus removeStatus{RendererCompletionProviderStatus::INVALID_STATE};
    if (item.reservation.key.kind == RendererCompletionWorkKind::RENDER)
    {
      const RendererCompletionToken completion{context, item.reservation.key.renderWork,
                                               RendererCompletionState::COMPLETE};
      const auto renderUse = target.FindOutstandingRenderUse(completion.work, context);
      if (!renderUse ||
          slots.ReconcileRenderWork(completion, renderUse->presentation, renderUse->content.target,
                                    renderUse->content) != RendererWorkTransitionStatus::ACCEPTED ||
          target.ReconcileWork(completion) != LibplaceboRenderTargetStatus::SUCCESS)
        return {RendererCompletionReconcileStatus::STALE_IDENTITY, result.completed, result.pending,
                result.contained};
      removeStatus = provider.RemoveTerminal(item.reservation);
    }
    else if (item.reservation.key.kind == RendererCompletionWorkKind::PRESENTATION)
    {
      const RendererPresentationCompletionToken completion{
          context, item.reservation.key.presentationUse, RendererCompletionState::COMPLETE};
      if (target.ReconcilePresentationUse(completion) != LibplaceboRenderTargetStatus::SUCCESS)
        return {RendererCompletionReconcileStatus::STALE_IDENTITY, result.completed, result.pending,
                result.contained};
      removeStatus = provider.RemoveTerminal(item.reservation);
    }
    else
    {
      return {RendererCompletionReconcileStatus::INVALID_RESULT, result.completed, result.pending,
              result.contained};
    }

    if (removeStatus != RendererCompletionProviderStatus::SUCCESS)
      return {ToReconcileStatus(removeStatus), result.completed, result.pending, result.contained};
    ++result.completed;
  }
  if (result.status == RendererCompletionReconcileStatus::SUCCESS && result.pending != 0)
    result.status = RendererCompletionReconcileStatus::PENDING;
  return result;
}

} // namespace KODI::VIDEO::LIBPLACEBO
