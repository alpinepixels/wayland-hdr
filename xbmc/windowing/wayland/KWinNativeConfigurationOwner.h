#pragma once

#include "KWinKdeOutputProtocol.h"
#include "KWinKdeOutputManagementProtocol.h"
#include "KWinOutputTransactionCallbackOwner.h"
#include "KWinNativeConfigurationSubmission.h"

#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace KODI::WINDOWING::WAYLAND
{

// Native configuration ownership on one Wayland owner sequence.
// Callback closures retain only weak value-only state.
class KWinNativeConfigurationOwner
{
  struct ReasonState
  {
    std::mutex mutex;
    std::uint64_t token{};
    std::string reason;
    bool stopped{};
  };

public:
  explicit KWinNativeConfigurationOwner(std::function<void()> ownerWake = {})
    : m_ownerThread(std::this_thread::get_id()),
      m_ownerWake(std::move(ownerWake)),
      m_reasonState(std::make_shared<ReasonState>())
  {
  }

  KWinNativeConfigurationOwner(
      const KWinNativeConfigurationOwner&) = delete;

  KWinNativeConfigurationOwner& operator=(
      const KWinNativeConfigurationOwner&) = delete;

  ~KWinNativeConfigurationOwner()
  {
    // Native proxy destruction on an unrelated thread is forbidden.
    if (!OnOwnerThread())
      std::terminate();

    Stop();
  }

  [[nodiscard]] bool Begin(
      std::uint64_t token,
      const KWinTransactionOutput& baseline,
      const KWinTransactionIntent& intent)
  {
    if (!OnOwnerThread() || m_stopped ||
        m_configuration.has_value())
      return false;

    if (!m_callbacks.Begin(token, baseline, intent))
      return false;

    m_token = token;
    m_preparedIntent = intent;
    m_applyIssued = false;

    {
      std::lock_guard lock(m_reasonState->mutex);
      m_reasonState->token = token;
      m_reasonState->reason.clear();
    }

    return true;
  }

  // A future integration point may supply a configuration created
  // after atomic policy/native proxy validation.
  //
  // The caller must own the same Wayland event sequence.
  // Empty configurations are rejected.
  [[nodiscard]] bool Adopt(
      std::uint64_t token,
      wayland::kde_output_configuration_v2_t configuration)
  {
    if (!OnOwnerThread() || m_stopped ||
        token == 0 || token != m_token ||
        m_configuration.has_value() ||
        !configuration ||
        m_callbacks.Phase() != KWinTransactionPhase::PREPARED)
      return false;

    auto callbacks = m_callbacks.MakeCallbacks(token);

    configuration.on_applied() =
        [callback = std::move(callbacks.applied), ownerWake = m_ownerWake]() {
          (void)callback();
          if (ownerWake)
            ownerWake();
        };

    configuration.on_failed() =
        [callback = std::move(callbacks.failed), ownerWake = m_ownerWake]() {
          (void)callback();
          if (ownerWake)
            ownerWake();
        };

    std::weak_ptr<ReasonState> weak = m_reasonState;

    configuration.on_failure_reason() =
        [weak, token](std::string reason) {
          if (auto state = weak.lock())
          {
            std::lock_guard lock(state->mutex);

            if (!state->stopped && state->token == token)
              state->reason = std::move(reason);
          }
        };

    m_configuration.emplace(std::move(configuration));
    return true;
  }


  // Proxy references are borrowed only during the synchronous validated native
  // callback. The immutable intent is the one admitted by Begin(), not a second
  // caller-supplied property payload.
  [[nodiscard]] KWinNativeSubmitResult SubmitConfiguration(
      std::uint64_t token,
      const wayland::kde_output_device_v2_t& device,
      const wayland::kde_output_device_mode_v2_t* mode)
  {
    if (!OnOwnerThread() || m_stopped || !m_configuration ||
        token == 0 || token != m_token || m_applyIssued ||
        m_callbacks.Phase() != KWinTransactionPhase::PREPARED)
      return KWinNativeSubmitResult::REJECTED;

    return SubmitKWinPreparedConfiguration(
        *m_configuration, device, mode, m_preparedIntent, m_applyIssued,
        [&] { return m_callbacks.MarkSubmitted(token); },
        [&] { (void)m_callbacks.Cancel(token); });
  }

  // Preserve the existing mode-only ingress until combined native authority
  // and restoration admission are wired. Never silently discard colour intent.
  [[nodiscard]] KWinNativeSubmitResult SubmitMode(
      std::uint64_t token,
      const wayland::kde_output_device_v2_t& device,
      const wayland::kde_output_device_mode_v2_t& mode)
  {
    if (!OnOwnerThread() || !m_preparedIntent.changeMode ||
        m_preparedIntent.changeHdr || m_preparedIntent.targetWcg)
      return KWinNativeSubmitResult::REJECTED;
    return SubmitConfiguration(token, device, &mode);
  }

  [[nodiscard]] bool CancelPrepared(std::uint64_t token)
  {
    if (!OnOwnerThread() || m_stopped || token != m_token || m_applyIssued ||
        m_callbacks.Phase() != KWinTransactionPhase::PREPARED)
      return false;
    return m_callbacks.Cancel(token);
  }

  [[nodiscard]] bool MarkTimedOut(std::uint64_t token)
  {
    return OnOwnerThread() && !m_stopped && m_callbacks.MarkTimedOut(token);
  }

  [[nodiscard]] bool MarkSuperseded(std::uint64_t token)
  {
    return OnOwnerThread() && !m_stopped && m_callbacks.MarkSuperseded(token);
  }

  [[nodiscard]] bool HasConfiguration() const
  {
    return OnOwnerThread() &&
           !m_stopped &&
           m_configuration.has_value();
  }

  [[nodiscard]] KWinTransactionPhase Phase() const
  {
    return m_callbacks.Phase();
  }

  [[nodiscard]] std::uint64_t Token() const { return m_token; }
  [[nodiscard]] bool TimedOut() const { return m_callbacks.TimedOut(); }
  [[nodiscard]] bool Superseded() const { return m_callbacks.Superseded(); }

  // Only completed, independently observed output values
  // are passed into the J4 reconciler.
  [[nodiscard]] bool Observe(
      std::uint64_t token,
      const KWinTransactionOutput& completed)
  {
    if (!OnOwnerThread() || m_stopped || token != m_token)
      return false;

    return m_callbacks.Observe(token, completed);
  }

  [[nodiscard]] std::optional<KWinTransactionOutput> VerifiedObservation(
      std::uint64_t token) const
  {
    if (!OnOwnerThread() || m_stopped || token != m_token)
      return std::nullopt;
    return m_callbacks.VerifiedObservation(token);
  }

  [[nodiscard]] bool ResolveColourTerminal(
      std::uint64_t token,
      std::chrono::steady_clock::time_point now,
      std::optional<std::uint64_t> currentDeviceGeneration)
  {
    return OnOwnerThread() && !m_stopped && token == m_token &&
           m_callbacks.ResolveColourTerminal(token, now, currentDeviceGeneration);
  }

  [[nodiscard]] std::optional<KWinColourTerminalResolution> ColourTerminalResolution(
      std::uint64_t token) const
  {
    if (!OnOwnerThread() || m_stopped || token != m_token)
      return std::nullopt;
    return m_callbacks.ColourTerminalResolution(token);
  }

  [[nodiscard]] std::string FailureReason() const
  {
    std::lock_guard lock(m_reasonState->mutex);
    return m_reasonState->reason;
  }

  // Native resource release is separate from transaction outcome.
  // Must be invoked after callback dispatch is quiescent.
  [[nodiscard]] bool ReleaseConfiguration()
  {
    if (!OnOwnerThread())
      return false;

    if (!m_configuration)
      return true;

    // Do not discard an active native transaction.
    const auto phase = m_callbacks.Phase();

    if (phase == KWinTransactionPhase::PREPARED ||
        phase == KWinTransactionPhase::SUBMITTED ||
        phase == KWinTransactionPhase::ACKED)
      return false;

    m_configuration.reset();
    return true;
  }

  // Caller guarantees Wayland callback dispatch is quiescent.
  void Stop()
  {
    if (!OnOwnerThread())
      std::terminate();

    if (m_stopped)
      return;

    m_stopped = true;

    // Revoke callback authority before native release.
    m_callbacks.Stop();

    {
      std::lock_guard lock(m_reasonState->mutex);
      m_reasonState->stopped = true;
    }

    // Final reference release invokes the generated
    // configuration's registered protocol destroy operation.
    m_configuration.reset();
  }

private:
  [[nodiscard]] bool OnOwnerThread() const
  {
    return std::this_thread::get_id() == m_ownerThread;
  }

  const std::thread::id m_ownerThread;
  std::function<void()> m_ownerWake;

  KWinOutputTransactionCallbackOwner m_callbacks;

  std::shared_ptr<ReasonState> m_reasonState;

  std::optional<wayland::kde_output_configuration_v2_t>
      m_configuration;

  KWinTransactionIntent m_preparedIntent;
  std::uint64_t m_token{};
  bool m_applyIssued{};
  bool m_stopped{};
};

} // namespace KODI::WINDOWING::WAYLAND
