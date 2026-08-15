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

std::vector<OpenGLContextRetirementResult> COpenGLContextLifetime::RetireCurrent()
{
  std::vector<std::shared_ptr<IOpenGLContextRetirementObserver>> observers;
  uint64_t generation{};
  {
    std::scoped_lock lock(m_state->mutex);
    if (m_state->state != OpenGLContextLifetimeState::CURRENT ||
        m_api.currentDisplay == nullptr || m_api.currentContext == nullptr ||
        m_api.currentDisplay() != m_state->display || m_api.currentContext() != m_state->context)
    {
      return {};
    }

    m_state->state = OpenGLContextLifetimeState::RETIRING;
    generation = m_state->generation;
    for (auto it = m_state->observers.begin(); it != m_state->observers.end();)
    {
      if (const auto observer = it->second.lock())
      {
        observers.emplace_back(observer);
        ++it;
      }
      else
      {
        it = m_state->observers.erase(it);
      }
    }
  }

  const OpenGLContextLifetimeLease lease{m_state, generation};
  std::vector<OpenGLContextRetirementResult> results;
  results.reserve(observers.size());
  for (const auto& observer : observers)
  {
    auto result = observer->OnOpenGLContextRetiring(lease);
    if (!result.IsExactFor(lease))
      result = {generation, OpenGLContextRetirementDisposition::FAILURE};
    results.emplace_back(result);
  }

  {
    std::scoped_lock lock(m_state->mutex);
    if (m_state->generation == generation && m_state->state == OpenGLContextLifetimeState::RETIRING)
    {
      m_state->state = OpenGLContextLifetimeState::INACTIVE;
      m_state->generation = 0;
      m_state->display = EGL_NO_DISPLAY;
      m_state->context = EGL_NO_CONTEXT;
    }
  }
  return results;
}

void COpenGLContextLifetime::Unregister(uint64_t registration)
{
  std::scoped_lock lock(m_state->mutex);
  m_state->observers.erase(registration);
}

} // namespace KODI::WINDOWING::WAYLAND
