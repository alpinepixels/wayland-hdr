/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "LibplaceboExecutionDomain.h"
#include "LibplaceboRenderTarget.h"
#include "RendererCompletion.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

class CLibplaceboRendererSlots;

/*!\brief The independent physical command categories tracked by S10. */
enum class RendererCompletionWorkKind
{
  INVALID,
  RENDER,
  PRESENTATION,
};

/*!\brief Backend-neutral exact key for one physical completion obligation. */
struct RendererCompletionKey
{
  RendererCompletionWorkKind kind{RendererCompletionWorkKind::INVALID};
  RendererWorkIdentity renderWork;
  RendererPresentationUseIdentity presentationUse;

  [[nodiscard]] static RendererCompletionKey Render(const RendererWorkIdentity& work)
  {
    return {RendererCompletionWorkKind::RENDER, work, {}};
  }
  [[nodiscard]] static RendererCompletionKey Presentation(
      const RendererPresentationUseIdentity& use)
  {
    return {RendererCompletionWorkKind::PRESENTATION, {}, use};
  }
  [[nodiscard]] bool IsValid() const
  {
    return (kind == RendererCompletionWorkKind::RENDER && renderWork.IsValid() &&
            !presentationUse.IsValid()) ||
           (kind == RendererCompletionWorkKind::PRESENTATION && !renderWork.IsValid() &&
            presentationUse.IsValid());
  }
  [[nodiscard]] bool operator==(const RendererCompletionKey& other) const
  {
    return kind == other.kind && renderWork == other.renderWork &&
           presentationUse == other.presentationUse;
  }
  [[nodiscard]] bool operator!=(const RendererCompletionKey& other) const
  {
    return !(*this == other);
  }
};

enum class RendererCompletionReservationState
{
  INVALID,
  RESERVED_PRE_ISSUE,
  ATTACHED_PENDING,
  ISSUE_OCCURRED_EVIDENCE_UNAVAILABLE,
  TERMINAL,
};

/*!\brief One non-reusable provider reservation, created before native issue. */
struct RendererCompletionReservation
{
  RendererCompletionKey key;
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboExecutionDomain executionDomain;
  uint64_t reservationGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return key.IsValid() && executionContext.IsValid() && executionDomain.IsValid() &&
           reservationGeneration != 0 &&
           (key.kind != RendererCompletionWorkKind::PRESENTATION ||
            key.presentationUse.executionContext == executionContext);
  }
  [[nodiscard]] bool operator==(const RendererCompletionReservation& other) const
  {
    return key == other.key && executionContext == other.executionContext &&
           executionDomain == other.executionDomain &&
           reservationGeneration == other.reservationGeneration;
  }
  [[nodiscard]] bool operator!=(const RendererCompletionReservation& other) const
  {
    return !(*this == other);
  }
};

struct LibplaceboPostRenderReceipt
{
  void* context{};
  bool (*validate)(void* context,
                   const RendererCompletionReservation& reservation) noexcept{};
  void (*complete)(void* context) noexcept{};
  // A backend may need to bind an additional exact reader to the completion
  // proof created by its provider. The proof is opaque here and is valid only
  // for this synchronous callback; the backend provider owns its interpretation.
  bool (*acceptNativeCompletion)(void* context,
                                 const RendererCompletionReservation& reservation,
                                 const void* acceptedProof) noexcept{};
  // Called after issue when the provider cannot supply completion evidence.
  // Such resources must be contained without borrowing an older marker.
  void (*containAfterIssue)(void* context, const void* acceptedProof) noexcept{};

  // Optional backend-specific exact ownership-return waits. The provider supplies
  // its own native wait-list storage; the receipt may not issue a second marker.
  bool (*nativeCompletionWaits)(void* context, void* nativeWaits) noexcept{};

  [[nodiscard]] bool IsValid() const noexcept { return context != nullptr && validate != nullptr; }
};

enum class RendererCompletionProviderStatus
{
  SUCCESS,
  RETRY_LATER,
  INVALID_RESERVATION,
  STALE_CONTEXT,
  STALE_DOMAIN,
  INVALID_STATE,
  EXPLICIT_EVIDENCE_UNAVAILABLE,
  ATTACH_FAILED_AFTER_ISSUE,
  POLL_FAILED,
  BACKEND_LOST,
};

struct RendererCompletionReservationResult
{
  RendererCompletionProviderStatus status{RendererCompletionProviderStatus::INVALID_RESERVATION};
  RendererCompletionReservation reservation;

  [[nodiscard]] bool IsAccepted() const
  {
    return status == RendererCompletionProviderStatus::SUCCESS && reservation.IsValid();
  }
};

enum class RendererCompletionPollDisposition
{
  PENDING,
  COMPLETE,
  CONTAINED_EVIDENCE_UNAVAILABLE,
  POLL_FAILED,
  BACKEND_LOST,
};

/*!\brief Exact backend-neutral result for one provider registry record. */
struct RendererCompletionPollResult
{
  RendererCompletionReservation reservation;
  RendererCompletionPollDisposition disposition{RendererCompletionPollDisposition::PENDING};

  [[nodiscard]] bool IsValid() const { return reservation.IsValid(); }
};

struct RendererCompletionPollBatch
{
  RendererCompletionProviderStatus status{RendererCompletionProviderStatus::SUCCESS};
  std::vector<RendererCompletionPollResult> results;
};

struct RendererCompletionRegistrySnapshot
{
  uint32_t capacity{};
  uint32_t activeReservations{};
  uint32_t attachedPending{};
  uint32_t contained{};

  [[nodiscard]] bool HasUnresolved() const
  {
    return attachedPending != 0 || contained != 0 || activeReservations != 0;
  }
};

/*!\brief Backend-owned completion-token registry boundary.
 *
 * Implementations own all native completion primitives privately. The generic
 * reservation value only prevents an after-issue tracking gap and carries no
 * completion evidence until AttachAfterIssue succeeds.
 */
class IRendererCompletionProvider
{
public:
  virtual ~IRendererCompletionProvider() = default;

  [[nodiscard]] virtual RendererCompletionReservationResult Reserve(
      const RendererCompletionKey& key,
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain) = 0;
  [[nodiscard]] virtual RendererCompletionProviderStatus CancelPreIssue(
      const RendererCompletionReservation& reservation) = 0;
  [[nodiscard]] virtual RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& reservation) = 0;
  [[nodiscard]] virtual RendererCompletionProviderStatus AttachAfterIssue(
      const RendererCompletionReservation& reservation,
      const LibplaceboPostRenderReceipt&)
  {
    return AttachAfterIssue(reservation);
  }
  [[nodiscard]] virtual RendererCompletionPollBatch Poll(
      const GraphicsExecutionContextIdentity& context, const LibplaceboExecutionDomain& domain) = 0;
  [[nodiscard]] virtual RendererCompletionProviderStatus RemoveTerminal(
      const RendererCompletionReservation& reservation) = 0;
  [[nodiscard]] virtual RendererCompletionRegistrySnapshot Snapshot() const = 0;
};

enum class RendererCompletionReconcileStatus
{
  SUCCESS,
  // CPU-side graph transaction was already owned. No completion polling or
  // publication mutation was performed; retry the same transaction later.
  CPU_BUSY,
  PENDING,
  CONTAINED,
  STALE_CONTEXT,
  STALE_IDENTITY,
  INVALID_RESULT,
};

[[nodiscard]] constexpr bool IsRendererCompletionBackendFailure(
    RendererCompletionReconcileStatus status) noexcept
{
  switch (status)
  {
    case RendererCompletionReconcileStatus::SUCCESS:
    case RendererCompletionReconcileStatus::CPU_BUSY:
    case RendererCompletionReconcileStatus::PENDING:
    case RendererCompletionReconcileStatus::CONTAINED:
      return false;
    case RendererCompletionReconcileStatus::STALE_CONTEXT:
    case RendererCompletionReconcileStatus::STALE_IDENTITY:
    case RendererCompletionReconcileStatus::INVALID_RESULT:
      return true;
  }
  return true;
}

[[nodiscard]] constexpr const char* RendererCompletionReconcileStatusName(
    RendererCompletionReconcileStatus status) noexcept
{
  switch (status)
  {
    case RendererCompletionReconcileStatus::SUCCESS:
      return "SUCCESS";
    case RendererCompletionReconcileStatus::CPU_BUSY:
      return "CPU_BUSY";
    case RendererCompletionReconcileStatus::PENDING:
      return "PENDING";
    case RendererCompletionReconcileStatus::CONTAINED:
      return "CONTAINED";
    case RendererCompletionReconcileStatus::STALE_CONTEXT:
      return "STALE_CONTEXT";
    case RendererCompletionReconcileStatus::STALE_IDENTITY:
      return "STALE_IDENTITY";
    case RendererCompletionReconcileStatus::INVALID_RESULT:
      return "INVALID_RESULT";
  }
  return "INVALID_RESULT";
}

struct RendererCompletionReconcileResult
{
  RendererCompletionReconcileStatus status{RendererCompletionReconcileStatus::INVALID_RESULT};
  uint32_t completed{};
  uint32_t pending{};
  uint32_t contained{};
};

/*!\brief Routes exact generic provider results to existing ownership owners.
 *
 * It owns no native completion primitive and never converts a failure into
 * completion. S10.2 supplies a GL provider; S10.1 tests inject a fake.
 */
class CLibplaceboCompletionCoordinator
{
public:
  using TargetResolver = std::function<LibplaceboRenderTargetResource*(const RendererWorkIdentity&)>;
  using RenderCompletionObserver = std::function<void(
      const RendererCompletionReservation&, LibplaceboRenderTargetResource&,
      const TargetRenderUseRecord&, const RendererCompletionToken&)>;
  [[nodiscard]] RendererCompletionReconcileResult PollAndReconcile(
      IRendererCompletionProvider& provider,
      CLibplaceboRendererSlots& slots,
      LibplaceboRenderTargetResource& target,
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain);
  [[nodiscard]] RendererCompletionReconcileResult PollAndReconcile(
      IRendererCompletionProvider& provider,
      CLibplaceboRendererSlots& slots,
      const TargetResolver& targetResolver,
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain);
  [[nodiscard]] RendererCompletionReconcileResult PollAndReconcile(
      IRendererCompletionProvider& provider,
      CLibplaceboRendererSlots& slots,
      const TargetResolver& targetResolver,
      const GraphicsExecutionContextIdentity& context,
      const LibplaceboExecutionDomain& domain,
      const RenderCompletionObserver& observer);

private:
  /*!
   * \brief Exact progress for one provider TERMINAL reservation.
   *
   * Provider TERMINAL records are intentionally replayable until
   * RemoveTerminal succeeds. Owner reconciliation is not replayable: target
   * presentation uses may be erased and completed render work may reject a
   * second transition. This journal records which exact owner mutations have
   * already been committed for one reservation generation so provider
   * acknowledgement can be retried without mutating those owners twice.
   *
   * No native completion primitive or target pointer is retained here.
   */
  struct TerminalReconcileProgress
  {
    RendererCompletionReservation reservation;
    std::optional<TargetRenderUseRecord> renderUse;
    bool slotApplied{};
    bool targetApplied{};
    bool completionObserved{};
    bool completionLogged{};
  };

  std::vector<TerminalReconcileProgress> m_terminalProgress;
};

} // namespace KODI::VIDEO::LIBPLACEBO
