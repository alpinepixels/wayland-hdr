#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace KODI::WINDOWING::WAYLAND
{

// Pure values. No Wayland objects or native proxy references.
struct KWinTransactionIdentity
{
  std::string uuid;
  std::string edidDigest;
  std::uint64_t deviceLifetime{};
};

struct KWinTransactionOutput
{
  KWinTransactionIdentity identity;
  std::uint64_t deviceGeneration{};
  std::uint64_t publicationGeneration{};
  std::uint64_t catalogueGeneration{};
  std::uint64_t presentationSurfaceGeneration{};
  std::uint32_t waylandOutputGlobal{};
  std::uint64_t currentModeIdentity{};

  int width{};
  int height{};
  int refreshMilliHz{};
  bool hdr{};
  // Timestamp copied from the same immutable completed KWin device batch.
  std::chrono::steady_clock::time_point observedAt{};
  // Read-only colour facts from the exact same batch as hdr and current mode.
  std::optional<bool> hdrSupported{};
  std::optional<bool> wcgSupported{};
  std::optional<bool> wcgEnabled{};
};

struct KWinTransactionIntent
{
  bool changeMode{};
  bool changeHdr{};
  int width{};
  int height{};
  int refreshMilliHz{};
  bool hdr{};
  std::uint64_t targetNativeModeIdentity{};
  // nullopt preserves WCG; false explicitly requests SDR gamut configuration.
  std::optional<bool> targetWcg{};
  // Also allows a mode-only operation inside a colour-aware display session.
  bool requireColourWitness{};

  bool operator==(const KWinTransactionIntent&) const = default;

  [[nodiscard]] bool RequiresColourWitness() const noexcept
  {
    return requireColourWitness || changeHdr || targetWcg.has_value();
  }
};

enum class KWinTransactionPhase
{
  IDLE,
  PREPARED,
  SUBMITTED,
  ACKED,
  VERIFIED,
  FAILED,
  CANCELLED
};

class KWinOutputTransactionLifecycle
{
public:
  [[nodiscard]] KWinTransactionPhase Phase() const
  {
    return m_phase;
  }

  [[nodiscard]] std::uint64_t Token() const
  {
    return m_token;
  }

  [[nodiscard]] bool Active() const
  {
    return m_phase == KWinTransactionPhase::PREPARED ||
           m_phase == KWinTransactionPhase::SUBMITTED ||
           m_phase == KWinTransactionPhase::ACKED;
  }

  [[nodiscard]] bool TimedOut() const { return m_timedOut; }
  [[nodiscard]] bool Superseded() const { return m_superseded; }

  // The caller must have independently authorized the proposal
  // against the completed native device and mode evidence.
  [[nodiscard]] bool Prepare(std::uint64_t token,
                             const KWinTransactionOutput& baseline,
                             const KWinTransactionIntent& intent)
  {
    if (Active() || token == 0 || token <= m_lastToken ||
        baseline.identity.uuid.empty() ||
        baseline.identity.edidDigest.empty() ||
        baseline.identity.deviceLifetime == 0 ||
        baseline.deviceGeneration == 0 ||
        baseline.publicationGeneration == 0 ||
        (!intent.changeMode && !intent.changeHdr && !intent.targetWcg))
      return false;

    if (intent.changeMode &&
        (intent.width <= 0 || intent.height <= 0 ||
         intent.refreshMilliHz <= 0 || intent.targetNativeModeIdentity == 0 ||
         baseline.catalogueGeneration == 0 ||
         baseline.presentationSurfaceGeneration == 0 ||
         baseline.waylandOutputGlobal == 0 || baseline.currentModeIdentity == 0))
      return false;

    if (intent.RequiresColourWitness() &&
        (baseline.width <= 0 || baseline.height <= 0 || baseline.refreshMilliHz <= 0 ||
         baseline.currentModeIdentity == 0 || baseline.catalogueGeneration == 0 ||
         baseline.presentationSurfaceGeneration == 0 || baseline.waylandOutputGlobal == 0 ||
         !baseline.wcgEnabled ||
         (intent.changeHdr && (baseline.hdrSupported != std::optional{true} ||
                               baseline.hdr == intent.hdr)) ||
         (intent.targetWcg && (baseline.wcgSupported != std::optional{true} ||
                               baseline.wcgEnabled == intent.targetWcg))))
      return false;

    m_token = token;
    m_lastToken = token;
    m_baseline = baseline;
    m_intent = intent;
    m_timedOut = false;
    m_superseded = false;
    m_phase = KWinTransactionPhase::PREPARED;
    return true;
  }

  [[nodiscard]] bool Submitted(std::uint64_t token)
  {
    if (token != m_token ||
        m_phase != KWinTransactionPhase::PREPARED)
      return false;

    m_phase = KWinTransactionPhase::SUBMITTED;
    return true;
  }

  [[nodiscard]] bool Applied(std::uint64_t token)
  {
    if (token != m_token ||
        m_phase != KWinTransactionPhase::SUBMITTED)
      return false;

    // Compositor acknowledgement is NOT observed completion.
    m_phase = KWinTransactionPhase::ACKED;
    return true;
  }

  [[nodiscard]] bool Failed(std::uint64_t token)
  {
    if (token != m_token || !Active())
      return false;

    m_phase = KWinTransactionPhase::FAILED;
    return true;
  }

  [[nodiscard]] bool Cancel(std::uint64_t token)
  {
    // Only a PREPARED configuration has not been issued to KWin and can be
    // cancelled locally. SUBMITTED/ACKED requests remain reconciliation
    // obligations because a local cancellation cannot retract apply().
    if (token != m_token || m_phase != KWinTransactionPhase::PREPARED)
      return false;

    m_phase = KWinTransactionPhase::CANCELLED;
    return true;
  }

  // A submitted KWin configuration cannot be cancelled safely. These flags
  // retain the unresolved transaction while recording why no new request may
  // replace it yet.
  [[nodiscard]] bool MarkTimedOut(std::uint64_t token)
  {
    if (token != m_token || !Active())
      return false;
    m_timedOut = true;
    return true;
  }

  [[nodiscard]] bool MarkSuperseded(std::uint64_t token)
  {
    if (token != m_token || !Active())
      return false;
    m_superseded = true;
    return true;
  }

  // Called when the authoritative output disappears or its
  // identity changes. A newer generation by itself is not
  // cancellation; it is evaluated by Observe().
  [[nodiscard]] bool RevalidateAuthority(
      std::uint64_t token,
      const KWinTransactionIdentity& current)
  {
    if (token != m_token || !Active())
      return false;

    if (!SameIdentity(current, m_baseline.identity))
    {
      if (m_phase == KWinTransactionPhase::PREPARED)
        m_phase = KWinTransactionPhase::CANCELLED;
      else
        m_superseded = true;
      return false;
    }

    return true;
  }

  [[nodiscard]] bool Observe(
      std::uint64_t token,
      const KWinTransactionOutput& observed,
      bool postAcknowledgementEvidence = false)
  {
    if (token != m_token || !Active())
      return false;

    if (!SameIdentity(observed.identity, m_baseline.identity))
    {
      if (m_intent.RequiresColourWitness() && m_phase != KWinTransactionPhase::PREPARED)
        m_superseded = true;
      else
        m_phase = KWinTransactionPhase::CANCELLED;
      return false;
    }

    // Observation before the applied acknowledgement cannot
    // independently confirm transaction completion.
    if (m_phase != KWinTransactionPhase::ACKED)
      return false;

    if (observed.publicationGeneration <=
            m_baseline.publicationGeneration ||
        observed.deviceGeneration <=
            m_baseline.deviceGeneration)
      return false;

    // A colour-aware mismatch may be a partially applied configuration. Do not resolve it
    // through the legacy mode-only failure path: that would permit native release without
    // a complete configuration-effect/ownership assessment. Keep reconciliation outstanding
    // until exact verification or separately qualified resolution evidence.
    if (m_intent.changeMode)
    {
      const bool exactTarget = observed.width == m_intent.width &&
                               observed.height == m_intent.height &&
                               observed.refreshMilliHz == m_intent.refreshMilliHz &&
                               observed.currentModeIdentity ==
                                   m_intent.targetNativeModeIdentity;
      if (!exactTarget)
      {
        if (postAcknowledgementEvidence && m_phase == KWinTransactionPhase::ACKED &&
            !m_intent.RequiresColourWitness())
          m_phase = KWinTransactionPhase::FAILED;
        return false;
      }
    }

    if (m_intent.changeHdr && observed.hdr != m_intent.hdr)
      return false;

    // For any unchanged property, the originally observed
    // physical state must remain unchanged.
    if (!m_intent.changeMode &&
        (observed.width != m_baseline.width ||
         observed.height != m_baseline.height ||
         observed.refreshMilliHz != m_baseline.refreshMilliHz ||
         observed.currentModeIdentity != m_baseline.currentModeIdentity))
      return false;

    if (!m_intent.changeHdr && observed.hdr != m_baseline.hdr)
    {
      if (postAcknowledgementEvidence && m_phase == KWinTransactionPhase::ACKED &&
          !m_intent.RequiresColourWitness())
        m_phase = KWinTransactionPhase::FAILED;
      return false;
    }

    // Colour-aware verification must account for both colour properties.
    // An incomplete or mismatched WCG observation cannot discharge the request.
    // Retain the legacy mode-only verification behaviour for R69 callers.
    if (m_intent.RequiresColourWitness() &&
        (!observed.wcgEnabled ||
         observed.wcgEnabled != (m_intent.targetWcg ? m_intent.targetWcg
                                                  : m_baseline.wcgEnabled)))
      return false;

    m_phase = KWinTransactionPhase::VERIFIED;
    return true;
  }

private:
  static bool SameIdentity(const KWinTransactionIdentity& a,
                           const KWinTransactionIdentity& b)
  {
    return a.uuid == b.uuid &&
           a.edidDigest == b.edidDigest &&
           a.deviceLifetime == b.deviceLifetime;
  }

  KWinTransactionPhase m_phase{KWinTransactionPhase::IDLE};
  std::uint64_t m_token{};
  std::uint64_t m_lastToken{};
  KWinTransactionOutput m_baseline;
  KWinTransactionIntent m_intent;
  bool m_timedOut{};
  bool m_superseded{};
};

} // namespace KODI::WINDOWING::WAYLAND
