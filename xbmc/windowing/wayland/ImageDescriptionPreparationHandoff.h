/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ImageDescriptionPreparation.h"
#include "cores/VideoPlayer/VideoOutputPreparationCollector.h"

#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace KODI::WINDOWING::WAYLAND
{

enum class WaylandImageDescriptionAuthorityValidation
{
  CURRENT,
  REVOKED,
  STALE_QUALIFICATION,
  STALE_RESOURCE,
  STALE_BINDING,
  STALE_SURFACE,
  INVALID,
};

class IWaylandImageDescriptionPreparationAuthority
{
public:
  virtual ~IWaylandImageDescriptionPreparationAuthority() = default;
  [[nodiscard]] virtual WaylandImageDescriptionAuthorityValidation Validate(
      const WaylandImageDescriptionPreparationEvent& event) const = 0;
};

enum class WaylandImageDescriptionCommitStatus
{
  PUBLISHED,
  UNCHANGED,
  REVOKED,
  STALE_QUALIFICATION,
  STALE_RESOURCE,
  STALE_BINDING,
  STALE_SURFACE,
  INVALID,
  PUBLICATION_REJECTED,
  GENERATION_EXHAUSTED,
};

struct WaylandImageDescriptionCommitResult
{
  WaylandImageDescriptionCommitStatus status{WaylandImageDescriptionCommitStatus::INVALID};
  KODI::VIDEO::OutputPreparationPublicationResult publicationResult;
};

class IWaylandImageDescriptionPreparationCommitter
{
public:
  virtual ~IWaylandImageDescriptionPreparationCommitter() = default;
  // Implementations serialize exact event revalidation and collector mutation against the same
  // central authority owner. They must never validate, unlock, and then publish.
  [[nodiscard]] virtual WaylandImageDescriptionCommitResult Commit(
      const WaylandImageDescriptionPreparationEvent& event,
      const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication) = 0;
};

enum class WaylandImageDescriptionHandoffResult
{
  ACCEPTED,
  DUPLICATE,
  STALE_QUALIFICATION,
  STALE_RESOURCE,
  STALE_BINDING,
  STALE_SURFACE,
  REVOKED,
  INVALID_EVENT,
  CLEANUP_ONLY,
  EMPTY,
  DRAIN_BUSY,
  PUBLICATION_REJECTED,
  GENERATION_EXHAUSTED,
};

struct WaylandImageDescriptionAcceptedPublication
{
  WaylandImageDescriptionPreparationEvent event;
  KODI::VIDEO::OutputImageDescriptionPreparationPublication publication;
  KODI::VIDEO::OutputPreparationPublicationResult sinkResult;
};

// This object owns dispatch and publication ordering only. It owns neither current authority nor
// collector truth. A non-blocking atomic claim permits one consumer to drain at a time without
// holding the queue mutex across authority validation, hooks, or publication.
class CWaylandImageDescriptionPreparationHandoff final
  : public IWaylandImageDescriptionPreparationEventDispatcher
{
public:
  CWaylandImageDescriptionPreparationHandoff(
      std::shared_ptr<IWaylandImageDescriptionPreparationAuthority> authority,
      std::shared_ptr<IWaylandImageDescriptionPreparationCommitter> committer)
    : m_authorityValidator(std::move(authority)),
      m_committer(std::move(committer))
  {
  }

  void Post(WaylandImageDescriptionPreparationEvent event) override;

  // READY callbacks may arrive on the Wayland dispatch thread. Notify the application owner
  // after queueing, without performing publication or runtime mutation on that thread.
  void SetReadyProgressionWake(std::function<void()> wake);

  [[nodiscard]] WaylandImageDescriptionHandoffResult DrainOne();
  [[nodiscard]] size_t PendingCount() const;
  [[nodiscard]] std::vector<WaylandImageDescriptionAcceptedPublication> GetAcceptedHistory() const;

  void SetBeforeCommitHookForTest(std::function<void()> hook);

private:
  enum class AcceptedTerminalState
  {
    READY,
    FAILED,
  };

  struct TerminalRecord
  {
    WaylandImageDescriptionPreparationEvent event;
    AcceptedTerminalState state{AcceptedTerminalState::FAILED};
  };

  [[nodiscard]] static WaylandImageDescriptionHandoffResult MapValidation(
      WaylandImageDescriptionAuthorityValidation validation);
  [[nodiscard]] static WaylandImageDescriptionHandoffResult MapCommit(
      WaylandImageDescriptionCommitStatus status);
  [[nodiscard]] WaylandImageDescriptionHandoffResult CheckTerminalHistory(
      const WaylandImageDescriptionPreparationEvent& event) const;
  void RecordAccepted(const WaylandImageDescriptionPreparationEvent& event,
                      const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication,
                      const KODI::VIDEO::OutputPreparationPublicationResult& sinkResult);

  // A preparation platform owns this handoff while callbacks may independently retain the
  // dispatcher. These must be weak: the platform is both authority and committer, so strong
  // references here would form a platform -> handoff -> platform cycle and keep a retired
  // receiver alive after teardown. DrainOne takes short-lived strong references only while it
  // validates/commits one exact event.
  const std::weak_ptr<IWaylandImageDescriptionPreparationAuthority> m_authorityValidator;
  const std::weak_ptr<IWaylandImageDescriptionPreparationCommitter> m_committer;
  mutable std::mutex m_mutex;
  std::deque<WaylandImageDescriptionPreparationEvent> m_pending;
  // Historical records used only for exact-resource deduplication and diagnostics; they do not
  // represent current authority.
  std::vector<TerminalRecord> m_terminalHistory;
  std::vector<WaylandImageDescriptionAcceptedPublication> m_acceptedHistory;
  std::function<void()> m_beforeCommitHook;
  std::function<void()> m_readyProgressionWake;
  std::atomic<bool> m_draining{false};
  // Only the successful single-consumer drain claim may read or advance this counter.
  uint64_t m_publicationGeneration{0};
};

} // namespace KODI::WINDOWING::WAYLAND
