/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <EGL/egl.h>

namespace KODI::WINDOWING::WAYLAND
{

enum class OpenGLContextLifetimeState
{
  INACTIVE,
  CURRENT,
  RETIRING,
};

struct OpenGLContextLifetimeSnapshot
{
  uint64_t generation{};
  OpenGLContextLifetimeState state{OpenGLContextLifetimeState::INACTIVE};

  [[nodiscard]] bool IsCurrent() const
  {
    return generation != 0 && state == OpenGLContextLifetimeState::CURRENT;
  }
};

enum class OpenGLContextRetirementDisposition
{
  QUIESCENT,
  PENDING_PHYSICAL_COMPLETION,
  CONTAINED,
  STALE,
  FAILURE,
  BACKEND_LOST,
};

class COpenGLContextLifetime;
struct OpenGLContextLifetimeStateRecord;

/*!
 * Non-native authority for one current or retiring OpenGL context lifetime.
 * Native EGL handles remain private to the Wayland/OpenGL owner.
 */
class OpenGLContextLifetimeLease
{
public:
  OpenGLContextLifetimeLease() = default;
  OpenGLContextLifetimeLease(OpenGLContextLifetimeLease&&) noexcept = default;
  OpenGLContextLifetimeLease& operator=(OpenGLContextLifetimeLease&&) noexcept = default;
  ~OpenGLContextLifetimeLease() = default;

  OpenGLContextLifetimeLease(const OpenGLContextLifetimeLease&) = delete;
  OpenGLContextLifetimeLease& operator=(const OpenGLContextLifetimeLease&) = delete;

  [[nodiscard]] bool IsValid() const;
  [[nodiscard]] uint64_t Generation() const;
  [[nodiscard]] OpenGLContextLifetimeState State() const;

private:
  friend class COpenGLContextLifetime;
  OpenGLContextLifetimeLease(std::shared_ptr<OpenGLContextLifetimeStateRecord> state,
                             uint64_t generation);

  std::shared_ptr<OpenGLContextLifetimeStateRecord> m_state;
  uint64_t m_generation{};
};

struct OpenGLContextRetirementResult
{
  uint64_t contextGeneration{};
  OpenGLContextRetirementDisposition disposition{OpenGLContextRetirementDisposition::STALE};

  [[nodiscard]] bool IsExactFor(const OpenGLContextLifetimeLease& lease) const;
};

enum class OpenGLContextRetirementStatus
{
  QUIESCENT,
  HELD,
  FAILURE,
};

struct OpenGLContextRetirementSummary
{
  uint64_t contextGeneration{};
  OpenGLContextRetirementStatus status{OpenGLContextRetirementStatus::FAILURE};
  std::vector<OpenGLContextRetirementResult> results;

  [[nodiscard]] bool AllowsContextDestruction() const
  {
    return status == OpenGLContextRetirementStatus::QUIESCENT;
  }
};

class IOpenGLContextRetirementObserver
{
public:
  virtual ~IOpenGLContextRetirementObserver() = default;
  [[nodiscard]] virtual OpenGLContextRetirementResult OnOpenGLContextRetiring(
      const OpenGLContextLifetimeLease& lease) = 0;
};

enum class OpenGLContextObserverRetentionStatus
{
  RETAINED,
  ALREADY_RETAINED,
  STALE_GENERATION,
  INVALID_OBSERVER,
  CONTEXT_UNAVAILABLE,
  WRONG_STATE,
  ID_EXHAUSTED,
};

struct OpenGLContextObserverRetentionResult
{
  uint64_t contextGeneration{};
  uint64_t retentionId{};
  OpenGLContextObserverRetentionStatus status{
      OpenGLContextObserverRetentionStatus::INVALID_OBSERVER};

  [[nodiscard]] bool IsRetained() const
  {
    return status == OpenGLContextObserverRetentionStatus::RETAINED ||
           status == OpenGLContextObserverRetentionStatus::ALREADY_RETAINED;
  }
};

class OpenGLContextRetirementObserverRegistration
{
public:
  OpenGLContextRetirementObserverRegistration() = default;
  OpenGLContextRetirementObserverRegistration(OpenGLContextRetirementObserverRegistration&& other) noexcept;
  OpenGLContextRetirementObserverRegistration& operator=(
      OpenGLContextRetirementObserverRegistration&& other) noexcept;
  ~OpenGLContextRetirementObserverRegistration();

  OpenGLContextRetirementObserverRegistration(const OpenGLContextRetirementObserverRegistration&) = delete;
  OpenGLContextRetirementObserverRegistration& operator=(
      const OpenGLContextRetirementObserverRegistration&) = delete;

  void Reset();
  [[nodiscard]] bool IsRegistered() const { return m_registration != 0; }

private:
  friend class COpenGLContextLifetime;
  OpenGLContextRetirementObserverRegistration(
      std::weak_ptr<OpenGLContextLifetimeStateRecord> state, uint64_t registration);

  std::weak_ptr<OpenGLContextLifetimeStateRecord> m_state;
  uint64_t m_registration{};
};

struct OpenGLContextLifetimeApi
{
  EGLDisplay (*currentDisplay)(){eglGetCurrentDisplay};
  EGLContext (*currentContext)(){eglGetCurrentContext};
};

/*!
 * Wayland/OpenGL-owned context identity authority. It deliberately has no
 * relationship to EGL display or surface lifetimes.
 */
class COpenGLContextLifetime
{
public:
  explicit COpenGLContextLifetime(OpenGLContextLifetimeApi api = {});

  [[nodiscard]] bool PublishCurrent();
  [[nodiscard]] OpenGLContextLifetimeSnapshot Snapshot() const;
  [[nodiscard]] std::optional<OpenGLContextLifetimeLease> AcquireCurrentLease(
      uint64_t expectedGeneration) const;
  [[nodiscard]] OpenGLContextRetirementObserverRegistration RegisterRetirementObserver(
      std::weak_ptr<IOpenGLContextRetirementObserver> observer);
  [[nodiscard]] OpenGLContextObserverRetentionResult RetainRetirementObserver(
      uint64_t expectedGeneration,
      std::shared_ptr<IOpenGLContextRetirementObserver> observer);
  [[nodiscard]] OpenGLContextRetirementSummary RetireCurrent();

private:
  friend class OpenGLContextRetirementObserverRegistration;
  void Unregister(uint64_t registration);

  OpenGLContextLifetimeApi m_api;
  std::shared_ptr<OpenGLContextLifetimeStateRecord> m_state;
};

} // namespace KODI::WINDOWING::WAYLAND
