#pragma once

#include "KWinOutputTransactionLifecycle.h"

#include <chrono>
#include <cstdint>
#include <optional>

namespace KODI::WINDOWING::WAYLAND
{

// B2-J4: value-only reconciliation of compositor acknowledgements
// against independently completed KWin output observations.
//
// Does not own, borrow or create Wayland proxies.
// Native configuration ownership is a separate qualification gate.
class KWinOutputTransactionReconciler
{
public:
  [[nodiscard]] KWinTransactionPhase Phase() const
  {
    return m_lifecycle.Phase();
  }

  [[nodiscard]] std::uint64_t Token() const
  {
    return m_lifecycle.Token();
  }

  [[nodiscard]] bool Active() const
  {
    return m_lifecycle.Active();
  }

  [[nodiscard]] bool TimedOut() const { return m_lifecycle.TimedOut(); }
  [[nodiscard]] bool Superseded() const { return m_lifecycle.Superseded(); }

  //! Exact completed observation that caused VERIFIED, including ACK-time reconciliation of a
  //! pre-ACK cached batch. No current/later device snapshot is consulted here.
  [[nodiscard]] std::optional<KWinTransactionOutput> VerifiedObservation(
      std::uint64_t token) const
  {
    if (token != m_lifecycle.Token() ||
        m_lifecycle.Phase() != KWinTransactionPhase::VERIFIED || !m_latest)
      return std::nullopt;
    return m_latest;
  }

  [[nodiscard]] bool Begin(
      std::uint64_t token,
      const KWinTransactionOutput& baseline,
      const KWinTransactionIntent& intent)
  {
    if (!m_lifecycle.Prepare(token, baseline, intent))
      return false;

    m_baseline = baseline;
    m_latest.reset();
    m_appliedAt = {};
    return true;
  }

  [[nodiscard]] bool MarkSubmitted(std::uint64_t token)
  {
    return m_lifecycle.Submitted(token);
  }

  [[nodiscard]] bool MarkTimedOut(std::uint64_t token)
  {
    return m_lifecycle.MarkTimedOut(token);
  }

  [[nodiscard]] bool MarkSuperseded(std::uint64_t token)
  {
    return m_lifecycle.MarkSuperseded(token);
  }

  // Returns true only when the observation verifies completion.
  //
  // A valid, newer observation received before applied is cached.
  // It is not interpreted as successful completion until ACK.
  [[nodiscard]] bool OnCompletedObservation(
      std::uint64_t token,
      const KWinTransactionOutput& observation)
  {
    if (token != m_lifecycle.Token() ||
        !m_lifecycle.Active())
      return false;

    const auto phase = m_lifecycle.Phase();

    if (phase != KWinTransactionPhase::SUBMITTED &&
        phase != KWinTransactionPhase::ACKED)
      return false;

    // The lifecycle itself checks identity, including device
    // lifetime. This can cancel a replaced physical device.
    if (phase == KWinTransactionPhase::ACKED)
    {
      // A callback may make the transaction ACKED after a completed batch was already cached
      // while SUBMITTED. Re-reading that same immutable generation must not promote a pre-ACK
      // mismatch into post-ACK resolution evidence. Only a newer completed batch can do that.
      // Still pass physical-device replacement through the lifecycle identity guard.
      const bool sameDevice = observation.identity.uuid == m_baseline.identity.uuid &&
                              observation.identity.edidDigest == m_baseline.identity.edidDigest &&
                              observation.identity.deviceLifetime ==
                                  m_baseline.identity.deviceLifetime;
      if (!sameDevice)
      {
        (void)m_lifecycle.Observe(token, observation, true);
        m_latest.reset();
        return false;
      }
      if (observation.publicationGeneration <= m_baseline.publicationGeneration ||
          observation.deviceGeneration <= m_baseline.deviceGeneration ||
          (m_latest &&
           (observation.publicationGeneration <= m_latest->publicationGeneration ||
            observation.deviceGeneration <= m_latest->deviceGeneration)))
        return false;

      const bool completedAfterAck = m_appliedAt != std::chrono::steady_clock::time_point{} &&
                                     observation.observedAt !=
                                         std::chrono::steady_clock::time_point{} &&
                                     observation.observedAt > m_appliedAt;
      const bool verified = m_lifecycle.Observe(token, observation, completedAfterAck);
      // Keep this new immutable generation even when it was completed before ACK and therefore
      // cannot resolve a mismatch. It prevents replay and permits a still newer batch to do so.
      m_latest = observation;

      return verified;
    }

    // In SUBMITTED, inspect identity first, including replacement.
    // Observe() is deliberately unable to verify pre-ACK.
    (void)m_lifecycle.Observe(token, observation, false);

    if (!m_lifecycle.Active())
    {
      m_latest.reset();
      return false;
    }

    // Only retain a completed publication newer in BOTH relevant
    // generations than the transaction's baseline.
    if (observation.publicationGeneration <=
            m_baseline.publicationGeneration ||
        observation.deviceGeneration <=
            m_baseline.deviceGeneration)
      return false;

    // A delayed older update must never replace a newer one.
    if (m_latest &&
        (observation.publicationGeneration <=
             m_latest->publicationGeneration ||
         observation.deviceGeneration <=
             m_latest->deviceGeneration))
      return false;

    m_latest = observation;
    return false;
  }

  // Returns true if the ACK was accepted, NOT if it was verified.
  [[nodiscard]] bool OnApplied(std::uint64_t token)
  {
    if (!m_lifecycle.Applied(token))
      return false;
    m_appliedAt = std::chrono::steady_clock::now();

    // A device publication may precede the compositor callback.
    // Reconcile the latest completed physical evidence here.
    if (m_latest)
      (void)m_lifecycle.Observe(token, *m_latest, false);

    return true;
  }

  [[nodiscard]] bool OnFailed(std::uint64_t token)
  {
    if (!m_lifecycle.Failed(token))
      return false;

    m_latest.reset();
    m_appliedAt = {};
    return true;
  }

  [[nodiscard]] bool OnAuthorityLost(std::uint64_t token)
  {
    if (m_lifecycle.Phase() == KWinTransactionPhase::PREPARED)
    {
      if (!m_lifecycle.Cancel(token))
        return false;
    }
    else if (!m_lifecycle.MarkSuperseded(token))
      return false;

    m_latest.reset();
    m_appliedAt = {};
    return true;
  }

  [[nodiscard]] bool RevalidateAuthority(
      std::uint64_t token,
      const KWinTransactionIdentity& identity)
  {
    const bool retained =
        m_lifecycle.RevalidateAuthority(token, identity);

    if (!retained)
    {
      m_latest.reset();
      m_appliedAt = {};
    }

    return retained;
  }

private:
  KWinOutputTransactionLifecycle m_lifecycle;
  KWinTransactionOutput m_baseline;
  std::optional<KWinTransactionOutput> m_latest;
  std::chrono::steady_clock::time_point m_appliedAt{};
};

} // namespace KODI::WINDOWING::WAYLAND
