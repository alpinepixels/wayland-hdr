#pragma once

#include "KWinKdeOutputProtocol.h"
#include "KWinKdeOutputManagementProtocol.h"
#include "KWinOutputTransactionCallbackOwner.h"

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

enum class KWinNativeSubmitResult
{
  REJECTED,
  SUBMITTED,
  UNCERTAIN
};

// Native configuration ownership, without configuration creation,
// output-property requests or apply().
//
// All methods controlling the native proxy execute on one owner
// sequence. Callback closures retain only weak value-only state.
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


  // J6E1: token-bound one-shot native mode submission.
  //
  // The device and mode references must originate from the
  // synchronous WithValidatedNative() callback while its observer
  // lock remains held. Never retain either reference.
  //
  // This method is not called by the J6E1 runtime.
  [[nodiscard]] KWinNativeSubmitResult SubmitMode(
      std::uint64_t token,
      const wayland::kde_output_device_v2_t& device,
      const wayland::kde_output_device_mode_v2_t& mode)
  {
    if (!OnOwnerThread() || m_stopped ||
        !m_configuration || !*m_configuration ||
        !device || !mode ||
        token == 0 || token != m_token ||
        m_applyIssued ||
        m_callbacks.Phase() != KWinTransactionPhase::PREPARED)
      return KWinNativeSubmitResult::REJECTED;

    // A property request alone does not apply a configuration.
    // Do not transition to SUBMITTED until the mode request
    // has been marshalled successfully.
    try
    {
      m_configuration->mode(device, mode);
    }
    catch (...)
    {
      (void)m_callbacks.Cancel(token);
      return KWinNativeSubmitResult::REJECTED;
    }

    if (!m_callbacks.MarkSubmitted(token))
      return KWinNativeSubmitResult::REJECTED;

    // Record one-shot admission before marshalling apply().
    // KWin's applied callback must observe SUBMITTED.
    m_applyIssued = true;

    try
    {
      m_configuration->apply();
    }
    catch (...)
    {
      // apply() may have marshalled before reporting an error. Preserve the
      // unresolved transaction and its callback/configuration ownership until
      // KWin acknowledgement or exact physical observation resolves it.
      return KWinNativeSubmitResult::UNCERTAIN;
    }

    // This is a submitted request, not KWin acknowledgement
    // and not independently verified physical output.
    return KWinNativeSubmitResult::SUBMITTED;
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

  std::uint64_t m_token{};
  bool m_applyIssued{};
  bool m_stopped{};
};

} // namespace KODI::WINDOWING::WAYLAND
