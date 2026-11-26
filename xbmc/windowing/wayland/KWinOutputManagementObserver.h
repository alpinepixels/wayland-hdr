#pragma once

#include "KWinKdeOutputManagementProtocol.h"
#include "Registry.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <string>

namespace KODI::WINDOWING::WAYLAND
{

// Capability observation only. No configuration object may be created here.
class CKWinOutputManagementObserver
{
  struct State
  {
    std::mutex mutex;
    wayland::kde_output_management_v2_t management;
    std::uint32_t globalName{};
    std::uint32_t negotiatedVersion{};
    std::uint64_t bindEvents{};
    std::uint64_t removalEvents{};
    bool bound{};
    bool compatibleProtocolObserved{};
    bool ambiguous{};
    bool stopped{};
    std::function<void()> ownerWake;
  };

public:
  CKWinOutputManagementObserver() = default;
  CKWinOutputManagementObserver(const CKWinOutputManagementObserver&) = delete;
  CKWinOutputManagementObserver& operator=(const CKWinOutputManagementObserver&) = delete;

  void Register(CRegistry& registry, std::function<void()> ownerWake = {})
  {
    auto state = std::make_shared<State>();
    state->ownerWake = std::move(ownerWake);
    {
      std::lock_guard lock(m_control);
      m_state = state;
    }

    std::weak_ptr<State> weak = state;

    registry.Request<wayland::kde_output_management_v2_t>(
        1, 22,
        [weak](std::uint32_t name, wayland::proxy_t&& proxy) {
          const auto s = weak.lock();
          if (s)
          {
            bool changed = false;
            {
              std::lock_guard lock(s->mutex);
              if (s->stopped)
                return;

              ++s->bindEvents;
              s->compatibleProtocolObserved = true;

              if (s->bound || s->ambiguous)
                s->ambiguous = true;
              else
              {
                s->management = wayland::kde_output_management_v2_t(proxy);
                s->globalName = name;
                s->negotiatedVersion = s->management.get_version();
                s->bound = true;
              }
              changed = true;
            }
            if (changed)
              NotifyOwner(s);
          }
        },
        [weak](std::uint32_t name) {
          const auto s = weak.lock();
          if (s)
          {
            bool changed = false;
            {
              std::lock_guard lock(s->mutex);
              ++s->removalEvents;

              if (s->bound && name == s->globalName)
              {
                s->management.proxy_release();
                s->bound = false;
                s->globalName = 0;
                s->negotiatedVersion = 0;
                changed = true;
              }

              // A removed management global must never retain control authority.
              // No new control authority is granted in this observer.
            }
            if (changed)
              NotifyOwner(s);
          }
        });
  }

  [[nodiscard]] bool HasCompatibleProtocol() const
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }
    if (!state)
      return false;
    std::lock_guard lock(state->mutex);
    return state->compatibleProtocolObserved;
  }


  // Creates a fresh native configuration object for one already-qualified
  // request. It does not configure an output or call apply(). Caller must
  // execute on the Wayland owner/dispatch sequence.
  [[nodiscard]]
  std::optional<wayland::kde_output_configuration_v2_t>
  CreateConfiguration()
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }

    if (!state)
      return std::nullopt;

    std::lock_guard lock(state->mutex);

    if (state->stopped || !state->bound || state->ambiguous ||
        state->negotiatedVersion < 1 || !state->management)
      return std::nullopt;

    auto configuration = state->management.create_configuration();
    if (!configuration)
      return std::nullopt;

    return std::optional<wayland::kde_output_configuration_v2_t>(
        std::move(configuration));
  }

  [[nodiscard]] std::string DiagnosticSnapshot() const
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }

    if (!state)
      return "state=NO_STATE";

    std::lock_guard lock(state->mutex);

    return "state=REQUESTED bound=" + std::to_string(state->bound) +
           " global=" + std::to_string(state->globalName) +
           " negotiatedVersion=" + std::to_string(state->negotiatedVersion) +
           " bindEvents=" + std::to_string(state->bindEvents) +
           " removalEvents=" + std::to_string(state->removalEvents) +
           " ambiguous=" + std::to_string(state->ambiguous) +
           " stopped=" + std::to_string(state->stopped);
  }

  [[nodiscard]] bool CanCreateConfiguration(std::uint32_t minimumVersion = 1) const
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = m_state;
    }

    if (!state)
      return false;

    std::lock_guard lock(state->mutex);
    return !state->stopped && state->bound && !state->ambiguous && state->negotiatedVersion >= minimumVersion &&
           static_cast<bool>(state->management);
  }

  void Stop()
  {
    std::shared_ptr<State> state;
    {
      std::lock_guard lock(m_control);
      state = std::move(m_state);
    }

    if (state)
    {
      std::lock_guard lock(state->mutex);
      state->stopped = true;
      state->bound = false;
      state->management.proxy_release();
    }
  }

private:
  static void NotifyOwner(const std::shared_ptr<State>& state)
  {
    std::function<void()> wake;
    {
      std::lock_guard lock(state->mutex);
      if (!state->stopped)
        wake = state->ownerWake;
    }
    if (wake)
      wake();
  }

  mutable std::mutex m_control;
  std::shared_ptr<State> m_state;
};

} // namespace KODI::WINDOWING::WAYLAND
