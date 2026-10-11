/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ImageDescriptionPreparationHandoff.h"
#include "ImageDescriptionPreparationOwner.h"
#include "cores/VideoPlayer/VideoOutputImageDescriptionPreparation.h"

#include <chrono>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

enum class WaylandActiveEquivalentSuccessorRoutingStatus
{
  REQUALIFIED,
  NOT_EQUIVALENT,
  RETRY_LATER,
};

class CWaylandImageDescriptionPreparationPlatform final
  : public KODI::VIDEO::IOutputImageDescriptionPreparationPlatform,
    public IWaylandImageDescriptionPreparationAuthority,
    public IWaylandImageDescriptionPreparationCommitter,
    public std::enable_shared_from_this<CWaylandImageDescriptionPreparationPlatform>
{
public:
  [[nodiscard]] static std::shared_ptr<CWaylandImageDescriptionPreparationPlatform> Create(
      std::shared_ptr<CWaylandImageDescriptionPreparationOwner> owner);

  void BindFactory(CWaylandImageDescriptionPreparationFactory* factory);
  void UnbindFactory(CWaylandImageDescriptionPreparationFactory* factory);
  [[nodiscard]] std::shared_ptr<IWaylandImageDescriptionPreparationEventDispatcher>
  GetEventDispatcher() const;
  void SetReadyProgressionWake(std::function<void()> wake);

  void SetCommitter(
      std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationCommitter> committer) override;
  using ReadyActivationRouter = std::function<void(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
      uint64_t preparedResourceGeneration,
      uint64_t bindingGeneration,
      uint64_t surfaceLifetimeToken)>;
  void SetReadyActivationRouter(ReadyActivationRouter router);
  // Handles the coordinator-owned post-promotion case. A requalified active resource remains
  // outside the preparation owner and must never be pulled back into this platform.
  using ActiveEquivalentSuccessorRouter = std::function<WaylandActiveEquivalentSuccessorRoutingStatus(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
      uint64_t preparedResourceGeneration)>;
  void SetActiveEquivalentSuccessorRouter(ActiveEquivalentSuccessorRouter router);
  // Consulted without platform locks before a new physical candidate is created. It prevents a
  // third retained physical object while the active transaction has provisional/retiring work.
  void SetPhysicalCandidateAdmission(
      std::function<bool(const KODI::VIDEO::OutputImageDescriptionPreparationCommand&)> admission);
  // Exact ownership handoff after a READY preparation moves its physical
  // lifetime into the active-output transaction. This ends only the
  // preparation-side observation; the coordinator remains responsible for
  // physical retirement/completion.
  [[nodiscard]] bool RecordPromotedPhysicalOwnershipTransfer(
      const WaylandImageDescriptionPreparationSnapshot& preparation);
  [[nodiscard]] KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus Submit(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command) override;
  size_t ProcessEvents(size_t maximumEvents) override;
  [[nodiscard]] KODI::VIDEO::OutputImageDescriptionPreparationLivenessSnapshot
  GetLivenessSnapshot(
      std::chrono::steady_clock::time_point now,
      const KODI::VIDEO::OutputImageDescriptionPreparationLivenessThresholds& thresholds)
      const override;

  [[nodiscard]] WaylandImageDescriptionAuthorityValidation Validate(
      const WaylandImageDescriptionPreparationEvent& event) const override;
  [[nodiscard]] WaylandImageDescriptionCommitResult Commit(
      const WaylandImageDescriptionPreparationEvent& event,
      const KODI::VIDEO::OutputImageDescriptionPreparationPublication& publication) override;

private:
  explicit CWaylandImageDescriptionPreparationPlatform(
      std::shared_ptr<CWaylandImageDescriptionPreparationOwner> owner);

  [[nodiscard]] KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus TryStartPending();
  [[nodiscard]] WaylandImageDescriptionAuthorityValidation ValidateLocked(
      const WaylandImageDescriptionPreparationEvent& event) const;
  void ClearCurrentLocked();
  struct LivenessRecord
  {
    KODI::VIDEO::OutputImageDescriptionPreparationCommand command;
    uint64_t preparedResourceGeneration{0};
    KODI::VIDEO::OutputImageDescriptionPreparationLivenessState state{
        KODI::VIDEO::OutputImageDescriptionPreparationLivenessState::QUEUED};
    KODI::VIDEO::OutputImageDescriptionPreparationProgressCause lastProgressCause{
        KODI::VIDEO::OutputImageDescriptionPreparationProgressCause::ADMITTED};
    uint64_t progressSequence{0};
    std::chrono::steady_clock::time_point admittedSince{};
    std::chrono::steady_clock::time_point lastProgress{};
    bool outstandingPhysicalWork{false};
  };
  void RecordLivenessTransitionLocked(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
      uint64_t preparedResourceGeneration,
      KODI::VIDEO::OutputImageDescriptionPreparationLivenessState state,
      KODI::VIDEO::OutputImageDescriptionPreparationProgressCause cause,
      bool outstandingPhysicalWork);
  void RecordEventLivenessTransitionLocked(
      const WaylandImageDescriptionPreparationEvent& event,
      KODI::VIDEO::OutputImageDescriptionPreparationLivenessState state,
      KODI::VIDEO::OutputImageDescriptionPreparationProgressCause cause,
      bool outstandingPhysicalWork);
  void TrimTerminalLivenessHistoryLocked();

  const std::shared_ptr<CWaylandImageDescriptionPreparationOwner> m_owner;
  std::shared_ptr<CWaylandImageDescriptionPreparationHandoff> m_handoff;

  mutable std::mutex m_mutex;
  std::mutex m_startMutex;
  CWaylandImageDescriptionPreparationFactory* m_factory{nullptr};
  std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationCommitter> m_committer;
  ReadyActivationRouter m_readyActivationRouter;
  ActiveEquivalentSuccessorRouter m_activeEquivalentSuccessorRouter;
  std::function<bool(const KODI::VIDEO::OutputImageDescriptionPreparationCommand&)>
      m_physicalCandidateAdmission;
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> m_pendingCommand;
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> m_currentCommand;
  std::optional<WaylandImageDescriptionPreparationRequest> m_currentRequest;
  uint64_t m_currentPreparedResourceGeneration{0};
  bool m_currentAuthorized{false};
  bool m_retirementRequested{false};
  std::deque<LivenessRecord> m_liveness;
  uint64_t m_livenessDispatcherProgressSequence{0};
};

} // namespace KODI::WINDOWING::WAYLAND
