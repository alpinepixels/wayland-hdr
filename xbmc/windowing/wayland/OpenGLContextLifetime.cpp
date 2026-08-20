/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "OpenGLContextLifetime.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace KODI::WINDOWING::WAYLAND
{

struct OpenGLContextLifetimeStateRecord
{
  mutable std::mutex mutex;
  uint64_t lastGeneration{};
  uint64_t generation{};
  OpenGLContextLifetimeState state{OpenGLContextLifetimeState::INACTIVE};
  EGLDisplay display{EGL_NO_DISPLAY};
  EGLContext context{EGL_NO_CONTEXT};
  uint64_t nextRegistration{};
  std::unordered_map<uint64_t, std::weak_ptr<IOpenGLContextRetirementObserver>> observers;
  // Once an exact observer reports unresolved physical work, context lifetime
  // authority retains it strongly until a later exact retirement retry proves
  // quiescence. Registration reset must not revoke this physical safety hold.
  std::unordered_map<uint64_t, std::shared_ptr<IOpenGLContextRetirementObserver>> heldObservers;
};

OpenGLContextLifetimeLease::OpenGLContextLifetimeLease(
    std::shared_ptr<OpenGLContextLifetimeStateRecord> state, uint64_t generation)
  : m_state(std::move(state)),
    m_generation(generation)
{
}

bool OpenGLContextLifetimeLease::IsValid() const
{
  if (!m_state)
    return false;
  std::scoped_lock lock(m_state->mutex);
  return m_generation != 0 && m_state->generation == m_generation &&
         (m_state->state == OpenGLContextLifetimeState::CURRENT ||
          m_state->state == OpenGLContextLifetimeState::RETIRING);
}

uint64_t OpenGLContextLifetimeLease::Generation() const
{
  return m_generation;
}

OpenGLContextLifetimeState OpenGLContextLifetimeLease::State() const
{
  if (!m_state)
    return OpenGLContextLifetimeState::INACTIVE;
  std::scoped_lock lock(m_state->mutex);
  return m_state->generation == m_generation ? m_state->state : OpenGLContextLifetimeState::INACTIVE;
}

bool OpenGLContextRetirementResult::IsExactFor(const OpenGLContextLifetimeLease& lease) const
{
  return lease.IsValid() && contextGeneration != 0 && contextGeneration == lease.Generation();
}

OpenGLContextRetirementObserverRegistration::OpenGLContextRetirementObserverRegistration(
    std::weak_ptr<OpenGLContextLifetimeStateRecord> state, uint64_t registration)
  : m_state(std::move(state)),
    m_registration(registration)
{
}

OpenGLContextRetirementObserverRegistration::OpenGLContextRetirementObserverRegistration(
    OpenGLContextRetirementObserverRegistration&& other) noexcept
  : m_state(std::move(other.m_state)),
    m_registration(std::exchange(other.m_registration, 0))
{
}

OpenGLContextRetirementObserverRegistration& OpenGLContextRetirementObserverRegistration::operator=(
    OpenGLContextRetirementObserverRegistration&& other) noexcept
{
  if (this != &other)
  {
    Reset();
    m_state = std::move(other.m_state);
    m_registration = std::exchange(other.m_registration, 0);
  }
  return *this;
}

OpenGLContextRetirementObserverRegistration::~OpenGLContextRetirementObserverRegistration()
{
  Reset();
}

void OpenGLContextRetirementObserverRegistration::Reset()
{
  const auto state = m_state.lock();
  if (state && m_registration != 0)
  {
    std::scoped_lock lock(state->mutex);
    state->observers.erase(m_registration);
  }
  m_registration = 0;
  m_state.reset();
}

COpenGLContextLifetime::COpenGLContextLifetime(OpenGLContextLifetimeApi api)
  : m_api(api),
    m_state(std::make_shared<OpenGLContextLifetimeStateRecord>())
{
}

bool COpenGLContextLifetime::PublishCurrent()
{
  if (m_api.currentDisplay == nullptr || m_api.currentContext == nullptr)
    return false;

  const EGLDisplay display = m_api.currentDisplay();
  const EGLContext context = m_api.currentContext();
  if (display == EGL_NO_DISPLAY || context == EGL_NO_CONTEXT)
    return false;

  std::scoped_lock lock(m_state->mutex);
  if (m_state->state != OpenGLContextLifetimeState::INACTIVE ||
      m_state->lastGeneration == std::numeric_limits<uint64_t>::max())
  {
    return false;
  }

  m_state->generation = ++m_state->lastGeneration;
  m_state->display = display;
  m_state->context = context;
  m_state->state = OpenGLContextLifetimeState::CURRENT;
  return true;
}

OpenGLContextLifetimeSnapshot COpenGLContextLifetime::Snapshot() const
{
  std::scoped_lock lock(m_state->mutex);
  return {m_state->generation, m_state->state};
}

std::optional<OpenGLContextLifetimeLease> COpenGLContextLifetime::AcquireCurrentLease(
    uint64_t expectedGeneration) const
{
  if (expectedGeneration == 0 || m_api.currentDisplay == nullptr || m_api.currentContext == nullptr)
    return std::nullopt;

  std::scoped_lock lock(m_state->mutex);
  if (m_state->state != OpenGLContextLifetimeState::CURRENT ||
      expectedGeneration != m_state->generation ||
      m_api.currentDisplay() != m_state->display || m_api.currentContext() != m_state->context)
  {
    return std::nullopt;
  }
  return OpenGLContextLifetimeLease{m_state, expectedGeneration};
}

OpenGLContextRetirementObserverRegistration COpenGLContextLifetime::RegisterRetirementObserver(
    std::weak_ptr<IOpenGLContextRetirementObserver> observer)
{
  if (observer.expired())
    return {};

  std::scoped_lock lock(m_state->mutex);
  if (m_state->nextRegistration == std::numeric_limits<uint64_t>::max())
    return {};
  const uint64_t registration = ++m_state->nextRegistration;
  m_state->observers.emplace(registration, std::move(observer));
  return {m_state, registration};
}

OpenGLContextObserverRetentionResult COpenGLContextLifetime::RetainRetirementObserver(
    uint64_t expectedGeneration,
    std::shared_ptr<IOpenGLContextRetirementObserver> observer)
{
  if (!observer)
  {
    return {expectedGeneration, 0, OpenGLContextObserverRetentionStatus::INVALID_OBSERVER};
  }

  std::scoped_lock lock(m_state->mutex);

  if (expectedGeneration == 0 || m_state->generation != expectedGeneration)
  {
    return {m_state->generation, 0, OpenGLContextObserverRetentionStatus::STALE_GENERATION};
  }

  if (m_state->state != OpenGLContextLifetimeState::CURRENT &&
      m_state->state != OpenGLContextLifetimeState::RETIRING)
  {
    return {m_state->generation, 0, OpenGLContextObserverRetentionStatus::WRONG_STATE};
  }

  if (m_api.currentDisplay == nullptr || m_api.currentContext == nullptr ||
      m_api.currentDisplay() != m_state->display || m_api.currentContext() != m_state->context)
  {
    return {m_state->generation, 0, OpenGLContextObserverRetentionStatus::CONTEXT_UNAVAILABLE};
  }

  for (const auto& [retentionId, retained] : m_state->heldObservers)
  {
    if (retained.get() == observer.get())
    {
      return {m_state->generation, retentionId,
              OpenGLContextObserverRetentionStatus::ALREADY_RETAINED};
    }
  }

  uint64_t retentionId{};
  for (auto it = m_state->observers.begin(); it != m_state->observers.end();)
  {
    if (const auto registered = it->second.lock())
    {
      if (registered.get() == observer.get())
      {
        retentionId = it->first;
        break;
      }
      ++it;
    }
    else
    {
      it = m_state->observers.erase(it);
    }
  }

  if (retentionId == 0)
  {
    if (m_state->nextRegistration == std::numeric_limits<uint64_t>::max())
    {
      return {m_state->generation, 0, OpenGLContextObserverRetentionStatus::ID_EXHAUSTED};
    }

    retentionId = ++m_state->nextRegistration;
    m_state->observers.emplace(retentionId, observer);
  }

  const auto [it, inserted] = m_state->heldObservers.emplace(retentionId, std::move(observer));
  if (!inserted)
  {
    return {m_state->generation, retentionId,
            it->second ? OpenGLContextObserverRetentionStatus::ALREADY_RETAINED
                       : OpenGLContextObserverRetentionStatus::CONTEXT_UNAVAILABLE};
  }

  return {m_state->generation, retentionId, OpenGLContextObserverRetentionStatus::RETAINED};
}

OpenGLContextRetirementSummary COpenGLContextLifetime::RetireCurrent()
{
  struct ObserverCall
  {
    uint64_t registration{};
    std::shared_ptr<IOpenGLContextRetirementObserver> observer;
  };

  std::vector<ObserverCall> observers;
  uint64_t generation{};
  bool retryingHeldRetirement{false};

  {
    std::scoped_lock lock(m_state->mutex);
    if ((m_state->state != OpenGLContextLifetimeState::CURRENT &&
         m_state->state != OpenGLContextLifetimeState::RETIRING) ||
        m_api.currentDisplay == nullptr || m_api.currentContext == nullptr ||
        m_api.currentDisplay() != m_state->display || m_api.currentContext() != m_state->context)
    {
      return {m_state->generation, OpenGLContextRetirementStatus::FAILURE, {}};
    }

    generation = m_state->generation;
    retryingHeldRetirement = m_state->state == OpenGLContextLifetimeState::RETIRING;
    m_state->state = OpenGLContextLifetimeState::RETIRING;

    if (retryingHeldRetirement)
    {
      observers.reserve(m_state->heldObservers.size());
      for (const auto& [registration, observer] : m_state->heldObservers)
        observers.push_back({registration, observer});
    }
    else
    {
      observers.reserve(m_state->observers.size());
      for (auto it = m_state->observers.begin(); it != m_state->observers.end();)
      {
        if (const auto observer = it->second.lock())
        {
          observers.push_back({it->first, std::move(observer)});
          ++it;
        }
        else
        {
          it = m_state->observers.erase(it);
        }
      }

      for (const auto& [retentionId, observer] : m_state->heldObservers)
      {
        bool alreadyScheduled{false};
        for (const auto& scheduled : observers)
        {
          if (scheduled.registration == retentionId)
          {
            alreadyScheduled = true;
            break;
          }
        }

        if (!alreadyScheduled)
          observers.push_back({retentionId, observer});
      }
    }
  }

  const OpenGLContextLifetimeLease lease{m_state, generation};
  OpenGLContextRetirementSummary summary;
  summary.contextGeneration = generation;
  summary.status = OpenGLContextRetirementStatus::QUIESCENT;
  summary.results.reserve(observers.size());

  std::unordered_map<uint64_t, std::shared_ptr<IOpenGLContextRetirementObserver>> nextHeld;
  bool failed{false};

  for (const auto& call : observers)
  {
    auto result = call.observer->OnOpenGLContextRetiring(lease);
    if (!result.IsExactFor(lease))
      result = {generation, OpenGLContextRetirementDisposition::FAILURE};

    summary.results.emplace_back(result);

    switch (result.disposition)
    {
      case OpenGLContextRetirementDisposition::QUIESCENT:
      case OpenGLContextRetirementDisposition::STALE:
        break;
      case OpenGLContextRetirementDisposition::PENDING_PHYSICAL_COMPLETION:
      case OpenGLContextRetirementDisposition::CONTAINED:
        nextHeld.emplace(call.registration, call.observer);
        break;
      case OpenGLContextRetirementDisposition::FAILURE:
      case OpenGLContextRetirementDisposition::BACKEND_LOST:
        nextHeld.emplace(call.registration, call.observer);
        failed = true;
        break;
    }
  }

  {
    std::scoped_lock lock(m_state->mutex);
    if (m_state->generation != generation ||
        m_state->state != OpenGLContextLifetimeState::RETIRING ||
        m_api.currentDisplay == nullptr || m_api.currentContext == nullptr ||
        m_api.currentDisplay() != m_state->display || m_api.currentContext() != m_state->context)
    {
      summary.status = OpenGLContextRetirementStatus::FAILURE;
      return summary;
    }

    m_state->heldObservers = std::move(nextHeld);

    if (failed)
    {
      summary.status = OpenGLContextRetirementStatus::FAILURE;
      return summary;
    }

    if (!m_state->heldObservers.empty())
    {
      summary.status = OpenGLContextRetirementStatus::HELD;
      return summary;
    }

    m_state->state = OpenGLContextLifetimeState::INACTIVE;
    m_state->generation = 0;
    m_state->display = EGL_NO_DISPLAY;
    m_state->context = EGL_NO_CONTEXT;
  }

  summary.status = OpenGLContextRetirementStatus::QUIESCENT;
  return summary;
}

void COpenGLContextLifetime::Unregister(uint64_t registration)
{
  std::scoped_lock lock(m_state->mutex);
  m_state->observers.erase(registration);
}

} // namespace KODI::WINDOWING::WAYLAND
