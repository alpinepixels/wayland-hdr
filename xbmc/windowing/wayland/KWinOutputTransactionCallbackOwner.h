#pragma once

#include "KWinOutputTransactionReconciler.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <utility>

namespace KODI::WINDOWING::WAYLAND
{

// Value-only model of token-scoped callbacks.
// This class does NOT own a native Wayland configuration proxy.
class KWinOutputTransactionCallbackOwner
{
  struct State
  {
    std::mutex mutex;
    KWinOutputTransactionReconciler reconciler;
    bool stopped{};
  };

public:
  struct Callbacks
  {
    std::function<bool()> applied;
    std::function<bool()> failed;
  };

  KWinOutputTransactionCallbackOwner()
    : m_state(std::make_shared<State>())
  {
  }

  KWinOutputTransactionCallbackOwner(
      const KWinOutputTransactionCallbackOwner&) = delete;
  KWinOutputTransactionCallbackOwner& operator=(
      const KWinOutputTransactionCallbackOwner&) = delete;

  ~KWinOutputTransactionCallbackOwner()
  {
    Stop();
  }

  [[nodiscard]] bool Begin(
      std::uint64_t token,
      const KWinTransactionOutput& baseline,
      const KWinTransactionIntent& intent)
  {
    auto state = AcquireState();
    if (!state)
      return false;

    std::lock_guard lock(state->mutex);

    if (state->stopped)
      return false;

    return state->reconciler.Begin(token, baseline, intent);
  }

  [[nodiscard]] bool MarkSubmitted(std::uint64_t token)
  {
    auto state = AcquireState();
    if (!state)
      return false;

    std::lock_guard lock(state->mutex);

    return !state->stopped &&
           state->reconciler.MarkSubmitted(token);
  }

  [[nodiscard]] bool MarkTimedOut(std::uint64_t token)
  {
    auto state = AcquireState();
    if (!state)
      return false;
    std::lock_guard lock(state->mutex);
    return !state->stopped && state->reconciler.MarkTimedOut(token);
  }

  [[nodiscard]] bool MarkSuperseded(std::uint64_t token)
  {
    auto state = AcquireState();
    if (!state)
      return false;
    std::lock_guard lock(state->mutex);
    return !state->stopped && state->reconciler.MarkSuperseded(token);
  }

  // Callback closures hold weak state, never this or a native proxy.
  // A callback is usable only by the transaction that created it.
  [[nodiscard]] Callbacks MakeCallbacks(std::uint64_t token) const
  {
    std::weak_ptr<State> weak = AcquireState();

    return {
      [weak, token]() {
        auto state = weak.lock();
        if (!state)
          return false;

        std::lock_guard lock(state->mutex);

        return !state->stopped &&
               state->reconciler.Token() == token &&
               state->reconciler.OnApplied(token);
      },
      [weak, token]() {
        auto state = weak.lock();
        if (!state)
          return false;

        std::lock_guard lock(state->mutex);

        return !state->stopped &&
               state->reconciler.Token() == token &&
               state->reconciler.OnFailed(token);
      }
    };
  }

  [[nodiscard]] bool Observe(
      std::uint64_t token,
      const KWinTransactionOutput& observation)
  {
    auto state = AcquireState();
    if (!state)
      return false;

    std::lock_guard lock(state->mutex);

    return !state->stopped &&
           state->reconciler.OnCompletedObservation(
               token, observation);
  }

  [[nodiscard]] std::optional<KWinTransactionOutput> VerifiedObservation(
      std::uint64_t token) const
  {
    auto state = AcquireState();
    if (!state)
      return std::nullopt;
    std::lock_guard lock(state->mutex);
    if (state->stopped)
      return std::nullopt;
    return state->reconciler.VerifiedObservation(token);
  }

  [[nodiscard]] bool ResolveColourTerminal(
      std::uint64_t token,
      std::chrono::steady_clock::time_point now,
      std::optional<std::uint64_t> currentDeviceGeneration)
  {
    auto state = AcquireState();
    if (!state)
      return false;
    std::lock_guard lock(state->mutex);
    return !state->stopped &&
           state->reconciler.ResolveColourTerminal(token, now, currentDeviceGeneration);
  }

  [[nodiscard]] std::optional<KWinColourTerminalResolution> ColourTerminalResolution(
      std::uint64_t token) const
  {
    auto state = AcquireState();
    if (!state)
      return std::nullopt;
    std::lock_guard lock(state->mutex);
    if (state->stopped)
      return std::nullopt;
    return state->reconciler.ColourTerminalResolution(token);
  }

  [[nodiscard]] bool Cancel(std::uint64_t token)
  {
    auto state = AcquireState();
    if (!state)
      return false;

    std::lock_guard lock(state->mutex);

    return !state->stopped &&
           state->reconciler.OnAuthorityLost(token);
  }

  [[nodiscard]] KWinTransactionPhase Phase() const
  {
    auto state = AcquireState();
    if (!state)
      return KWinTransactionPhase::CANCELLED;

    std::lock_guard lock(state->mutex);
    return state->reconciler.Phase();
  }

  [[nodiscard]] bool TimedOut() const
  {
    auto state = AcquireState();
    if (!state)
      return false;
    std::lock_guard lock(state->mutex);
    return state->reconciler.TimedOut();
  }

  [[nodiscard]] bool Superseded() const
  {
    auto state = AcquireState();
    if (!state)
      return false;
    std::lock_guard lock(state->mutex);
    return state->reconciler.Superseded();
  }

  void Stop()
  {
    // The owner stops accepting callbacks before releasing its state.
    std::shared_ptr<State> state;
    {
      std::lock_guard ownerLock(m_ownerMutex);
      state = std::exchange(m_state, {});
    }
    if (!state)
      return;

    std::lock_guard lock(state->mutex);
    state->stopped = true;

    if (state->reconciler.Active())
      (void)state->reconciler.OnAuthorityLost(
          state->reconciler.Token());
  }

private:
  [[nodiscard]] std::shared_ptr<State> AcquireState() const
  {
    std::lock_guard lock(m_ownerMutex);
    return m_state;
  }

  // Protects the owner's shared_ptr itself.
  // State::mutex independently protects the reconciler.
  mutable std::mutex m_ownerMutex;
  std::shared_ptr<State> m_state;
};

} // namespace KODI::WINDOWING::WAYLAND
