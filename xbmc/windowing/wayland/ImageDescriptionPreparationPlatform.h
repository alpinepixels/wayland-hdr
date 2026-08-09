/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "ImageDescriptionPreparationHandoff.h"
#include "ImageDescriptionPreparationOwner.h"
#include "cores/VideoPlayer/VideoOutputImageDescriptionPreparation.h"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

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

  void SetCommitter(
      std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationCommitter> committer) override;
  using ReadyActivationRouter = std::function<void(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command,
      uint64_t preparedResourceGeneration,
      uint64_t bindingGeneration,
      uint64_t surfaceLifetimeToken)>;
  void SetReadyActivationRouter(ReadyActivationRouter router);
  // Consulted without platform locks before a new physical candidate is created. It prevents a
  // third retained physical object while the active transaction has provisional/retiring work.
  void SetPhysicalCandidateAdmission(
      std::function<bool(const KODI::VIDEO::OutputImageDescriptionPreparationCommand&)> admission);
  [[nodiscard]] KODI::VIDEO::OutputImageDescriptionPreparationSubmissionStatus Submit(
      const KODI::VIDEO::OutputImageDescriptionPreparationCommand& command) override;
  size_t ProcessEvents(size_t maximumEvents) override;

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

  const std::shared_ptr<CWaylandImageDescriptionPreparationOwner> m_owner;
  std::shared_ptr<CWaylandImageDescriptionPreparationHandoff> m_handoff;

  mutable std::mutex m_mutex;
  std::mutex m_startMutex;
  CWaylandImageDescriptionPreparationFactory* m_factory{nullptr};
  std::weak_ptr<KODI::VIDEO::IOutputImageDescriptionPreparationCommitter> m_committer;
  ReadyActivationRouter m_readyActivationRouter;
  std::function<bool(const KODI::VIDEO::OutputImageDescriptionPreparationCommand&)>
      m_physicalCandidateAdmission;
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> m_pendingCommand;
  std::optional<KODI::VIDEO::OutputImageDescriptionPreparationCommand> m_currentCommand;
  std::optional<WaylandImageDescriptionPreparationRequest> m_currentRequest;
  uint64_t m_currentPreparedResourceGeneration{0};
  bool m_currentAuthorized{false};
  bool m_retirementRequested{false};
};

} // namespace KODI::WINDOWING::WAYLAND
