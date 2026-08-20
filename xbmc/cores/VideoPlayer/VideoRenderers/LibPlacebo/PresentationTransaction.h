/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "LibplaceboExecutionDomain.h"
#include "PresentationResources.h"
#include "RendererCompletion.h"
#include "RendererSlotHandle.h"
#include "RendererWork.h"
#include "cores/VideoPlayer/VideoRenderers/BaseRenderer.h"
#include "cores/VideoPlayer/VideoRenderers/RendererQualifiedExecution.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

/*! \brief Diagnostic identity for one attempted presentation execution.
 *
 * This is deliberately not a replacement for either RenderManager's
 * RenderFrameHandle ownership or the renderer-local RendererSlotHandle.
 * transactionGeneration is issued solely to distinguish attempts which have
 * otherwise identical input identities in diagnostics and tests.
 */
struct PresentationTransactionIdentity
{
  VideoPictureIdentity presentation;
  RenderFrameHandle frame;
  RendererSlotHandle rendererSlot;
  uint64_t transactionGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return presentation.IsPresentationAdmissible() && frame.index >= 0 &&
           frame.HasGeneration() && rendererSlot.IsValid() && transactionGeneration != 0;
  }

  [[nodiscard]] bool operator==(const PresentationTransactionIdentity& other) const noexcept
  {
    return presentation.epoch == other.presentation.epoch &&
           presentation.sequence == other.presentation.sequence &&
           presentation.timelineGeneration == other.presentation.timelineGeneration && frame == other.frame &&
           rendererSlot == other.rendererSlot &&
           transactionGeneration == other.transactionGeneration;
  }
};

enum class PresentationTransactionState
{
  PREPARED,
  AUTHORIZED,
  CANCELLED,
  ABORTED,
};

enum class PresentationTransactionInvalidation
{
  NONE,
  SEEK,
  FLUSH,
  DECODER_REOPEN,
  TIMELINE_CHANGED,
  RENDERER_REPLACED,
  PRESENTATION_AUTHORIZATION_REVOKED,
  EXECUTION_PRECONDITION_FAILED,
};

/*! \brief Immutable execution binding prepared before native work may issue.
 *
 * RenderManager remains the sole owner of the RenderFrameHandle slot. This
 * value binds an already-qualified execution request to that exact handle,
 * renderer-local resource slot, execution context, and domain. Native issue
 * is forbidden until the factory has made the PREPARED -> AUTHORIZED
 * transition using current RenderManager authorization.
 */
struct PresentationTransaction
{
  PresentationTransactionIdentity identity;
  double pts{};
  RendererFieldRealizationIdentity fieldRealization;
  KODI::VIDEO::QualifiedVideoExecution execution;
  PresentationResourceSet resources;
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboExecutionDomain executionDomain;
  PresentationTransactionState state{PresentationTransactionState::PREPARED};
  PresentationTransactionInvalidation invalidation{PresentationTransactionInvalidation::NONE};
  std::optional<RendererPresentationAuthorization> authorization;

  [[nodiscard]] bool IsStructurallyValid() const noexcept;
  [[nodiscard]] bool IsAuthorizedForNativeIssue() const noexcept;
};

struct PresentationTransactionPreparation
{
  VideoPictureIdentity presentation;
  RenderFrameHandle frame;
  RendererSlotHandle rendererSlot;
  double pts{};
  RendererFieldRealizationIdentity fieldRealization;
  KODI::VIDEO::QualifiedVideoExecution execution;
  PresentationResourceSet resources;
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboExecutionDomain executionDomain;
};

enum class PresentationTransactionStatus
{
  ACCEPTED,
  INVALID_PREPARATION,
  GENERATION_EXHAUSTED,
  INVALID_AUTHORIZATION,
  AUTHORIZATION_REVOKED,
  INVALID_TRANSITION,
};

struct PresentationTransactionResult
{
  PresentationTransactionStatus status{PresentationTransactionStatus::INVALID_PREPARATION};
  PresentationTransaction transaction;

  [[nodiscard]] bool IsAccepted() const noexcept
  {
    return status == PresentationTransactionStatus::ACCEPTED;
  }
};

/*! \brief Exact diagnostic binding between an issued transaction and GPU completion.
 *
 * RendererWorkIdentity and RendererCompletionToken remain the physical
 * completion/release authority. This value adds only the transaction proof
 * that produced that work; it cannot release a slot or complete a fence.
 */
struct PresentationTransactionCompletionBinding
{
  PresentationTransactionIdentity transaction;
  RendererWorkIdentity work;
  RendererCompletionToken completion;

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return transaction.IsValid() && work.IsValid() &&
           work.slot == transaction.rendererSlot && completion.IsExactFor(
                                                       completion.executionContext, work);
  }
};

enum class PresentationTransactionCompletionBindingStatus
{
  ACCEPTED,
  INVALID_TRANSACTION,
  STALE_WORK,
  INVALID_COMPLETION,
};

struct PresentationTransactionCompletionBindingResult
{
  PresentationTransactionCompletionBindingStatus status{
      PresentationTransactionCompletionBindingStatus::INVALID_TRANSACTION};
  std::optional<PresentationTransactionCompletionBinding> binding;

  [[nodiscard]] bool IsAccepted() const noexcept
  {
    return status == PresentationTransactionCompletionBindingStatus::ACCEPTED && binding.has_value();
  }
};

/*! \brief Issues transaction diagnostics identities and validates transitions.
 *
 * The factory has no slot state and cannot allocate, release, or retire a
 * RenderFrameHandle. It only validates immutable bindings and the one
 * scheduling authorization which permits native issue.
 */
class PresentationTransactionFactory
{
public:
  explicit PresentationTransactionFactory(uint64_t lastTransactionGeneration = 0)
    : m_lastTransactionGeneration(lastTransactionGeneration)
  {
  }

  [[nodiscard]] PresentationTransactionResult Prepare(
      const PresentationTransactionPreparation& preparation);
  [[nodiscard]] PresentationTransactionResult Authorize(
      const PresentationTransaction& transaction,
      const RendererPresentationAuthorization& authorization,
      const IRendererPresentationAuthorizationValidator& validator) const;
  [[nodiscard]] PresentationTransactionResult CancelPreExecution(
      const PresentationTransaction& transaction,
      PresentationTransactionInvalidation invalidation) const;
  [[nodiscard]] PresentationTransactionResult AbortPreExecution(
      const PresentationTransaction& transaction,
      PresentationTransactionInvalidation invalidation) const;
  [[nodiscard]] static PresentationTransactionCompletionBindingResult BindIssuedCompletion(
      const PresentationTransaction& transaction,
      const RendererWorkIdentity& work,
      const RendererCompletionToken& completion);

private:
  uint64_t m_lastTransactionGeneration{};
};

} // namespace KODI::VIDEO::LIBPLACEBO
