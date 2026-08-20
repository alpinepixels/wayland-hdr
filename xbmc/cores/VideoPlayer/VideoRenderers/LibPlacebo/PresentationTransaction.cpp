/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "PresentationTransaction.h"

#include <limits>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
bool SamePresentation(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

bool MatchesExecution(const PresentationTransactionIdentity& identity,
                      const KODI::VIDEO::QualifiedVideoExecution& execution)
{
  const auto* executionIdentity = execution.Identity();
  const auto* executionHandle = execution.Handle();
  return execution.IsGenerationQualified() && executionIdentity != nullptr &&
         executionHandle != nullptr && SamePresentation(*executionIdentity, identity.presentation) &&
         *executionHandle == identity.frame;
}

bool MatchesAuthorization(const PresentationTransaction& transaction,
                          const RendererPresentationAuthorization& authorization)
{
  return authorization.IsStructurallyValid() &&
         SamePresentation(authorization.identity, transaction.identity.presentation) &&
         authorization.handle == transaction.identity.frame &&
         authorization.rendererExecutionGeneration ==
             transaction.execution.RendererExecutionGeneration();
}

PresentationTransactionResult InvalidTransition(const PresentationTransaction& transaction)
{
  return {PresentationTransactionStatus::INVALID_TRANSITION, transaction};
}
} // unnamed namespace

bool PresentationTransaction::IsStructurallyValid() const noexcept
{
  if (!identity.IsValid() || !fieldRealization.IsValid() || !executionContext.IsValid() ||
      !executionDomain.IsValid() || !resources.IsStructurallyValid() ||
      !SamePresentation(resources.presentationIdentity, identity.presentation) || !resources.primary.primaryHandle ||
      *resources.primary.primaryHandle != identity.frame || !MatchesExecution(identity, execution))
    return false;

  switch (state)
  {
    case PresentationTransactionState::PREPARED:
      return invalidation == PresentationTransactionInvalidation::NONE && !authorization;

    case PresentationTransactionState::AUTHORIZED:
      return invalidation == PresentationTransactionInvalidation::NONE && authorization &&
             MatchesAuthorization(*this, *authorization);

    case PresentationTransactionState::CANCELLED:
    case PresentationTransactionState::ABORTED:
      return invalidation != PresentationTransactionInvalidation::NONE && !authorization;
  }

  return false;
}

bool PresentationTransaction::IsAuthorizedForNativeIssue() const noexcept
{
  return state == PresentationTransactionState::AUTHORIZED && IsStructurallyValid();
}

PresentationTransactionResult PresentationTransactionFactory::Prepare(
    const PresentationTransactionPreparation& preparation)
{
  if (m_lastTransactionGeneration == std::numeric_limits<uint64_t>::max())
    return {PresentationTransactionStatus::GENERATION_EXHAUSTED, {}};

  PresentationTransaction transaction;
  transaction.identity = {preparation.presentation, preparation.frame, preparation.rendererSlot,
                          m_lastTransactionGeneration + 1};
  transaction.pts = preparation.pts;
  transaction.fieldRealization = preparation.fieldRealization;
  transaction.execution = preparation.execution;
  transaction.resources = preparation.resources;
  transaction.executionContext = preparation.executionContext;
  transaction.executionDomain = preparation.executionDomain;

  if (!transaction.IsStructurallyValid())
    return {PresentationTransactionStatus::INVALID_PREPARATION, {}};

  ++m_lastTransactionGeneration;
  return {PresentationTransactionStatus::ACCEPTED, std::move(transaction)};
}

PresentationTransactionResult PresentationTransactionFactory::Authorize(
    const PresentationTransaction& transaction,
    const RendererPresentationAuthorization& authorization,
    const IRendererPresentationAuthorizationValidator& validator) const
{
  if (!transaction.IsStructurallyValid() || transaction.state != PresentationTransactionState::PREPARED)
    return InvalidTransition(transaction);

  if (!MatchesAuthorization(transaction, authorization))
    return {PresentationTransactionStatus::INVALID_AUTHORIZATION, transaction};

  if (!validator.IsCurrent(authorization))
    return {PresentationTransactionStatus::AUTHORIZATION_REVOKED, transaction};

  auto authorized = transaction;
  authorized.state = PresentationTransactionState::AUTHORIZED;
  authorized.authorization = authorization;
  return {PresentationTransactionStatus::ACCEPTED, std::move(authorized)};
}

PresentationTransactionResult PresentationTransactionFactory::CancelPreExecution(
    const PresentationTransaction& transaction,
    PresentationTransactionInvalidation invalidation) const
{
  if (!transaction.IsStructurallyValid() || transaction.state != PresentationTransactionState::PREPARED ||
      invalidation == PresentationTransactionInvalidation::NONE)
    return InvalidTransition(transaction);

  auto cancelled = transaction;
  cancelled.state = PresentationTransactionState::CANCELLED;
  cancelled.invalidation = invalidation;
  return {PresentationTransactionStatus::ACCEPTED, std::move(cancelled)};
}

PresentationTransactionResult PresentationTransactionFactory::AbortPreExecution(
    const PresentationTransaction& transaction,
    PresentationTransactionInvalidation invalidation) const
{
  if (!transaction.IsStructurallyValid() || transaction.state != PresentationTransactionState::PREPARED ||
      invalidation == PresentationTransactionInvalidation::NONE)
    return InvalidTransition(transaction);

  auto aborted = transaction;
  aborted.state = PresentationTransactionState::ABORTED;
  aborted.invalidation = invalidation;
  return {PresentationTransactionStatus::ACCEPTED, std::move(aborted)};
}

PresentationTransactionCompletionBindingResult
PresentationTransactionFactory::BindIssuedCompletion(const PresentationTransaction& transaction,
                                                      const RendererWorkIdentity& work,
                                                      const RendererCompletionToken& completion)
{
  if (!transaction.IsAuthorizedForNativeIssue())
    return {PresentationTransactionCompletionBindingStatus::INVALID_TRANSACTION, std::nullopt};
  if (!work.IsValid() || work.slot != transaction.identity.rendererSlot ||
      work.resource != transaction.resources.primary)
  {
    return {PresentationTransactionCompletionBindingStatus::STALE_WORK, std::nullopt};
  }
  if (!completion.IsExactFor(transaction.executionContext, work))
    return {PresentationTransactionCompletionBindingStatus::INVALID_COMPLETION, std::nullopt};

  PresentationTransactionCompletionBinding binding{transaction.identity, work, completion};
  if (!binding.IsStructurallyValid())
    return {PresentationTransactionCompletionBindingStatus::INVALID_COMPLETION, std::nullopt};
  return {PresentationTransactionCompletionBindingStatus::ACCEPTED, std::move(binding)};
}

} // namespace KODI::VIDEO::LIBPLACEBO
