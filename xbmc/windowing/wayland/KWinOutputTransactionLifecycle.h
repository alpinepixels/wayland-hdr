#pragma once

#include <cstdint>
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

  int width{};
  int height{};
  int refreshMilliHz{};
  bool hdr{};
};

struct KWinTransactionIntent
{
  bool changeMode{};
  bool changeHdr{};
  int width{};
  int height{};
  int refreshMilliHz{};
  bool hdr{};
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
        (!intent.changeMode && !intent.changeHdr))
      return false;

    if (intent.changeMode &&
        (intent.width <= 0 || intent.height <= 0 ||
         intent.refreshMilliHz <= 0))
      return false;

    m_token = token;
    m_lastToken = token;
    m_baseline = baseline;
    m_intent = intent;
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
    if (token != m_token || !Active())
      return false;

    m_phase = KWinTransactionPhase::CANCELLED;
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
      m_phase = KWinTransactionPhase::CANCELLED;
      return false;
    }

    return true;
  }

  [[nodiscard]] bool Observe(
      std::uint64_t token,
      const KWinTransactionOutput& observed)
  {
    if (token != m_token || !Active())
      return false;

    if (!SameIdentity(observed.identity, m_baseline.identity))
    {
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

    if (m_intent.changeMode &&
        (observed.width != m_intent.width ||
         observed.height != m_intent.height ||
         observed.refreshMilliHz != m_intent.refreshMilliHz))
      return false;

    if (m_intent.changeHdr && observed.hdr != m_intent.hdr)
      return false;

    // For any unchanged property, the originally observed
    // physical state must remain unchanged.
    if (!m_intent.changeMode &&
        (observed.width != m_baseline.width ||
         observed.height != m_baseline.height ||
         observed.refreshMilliHz != m_baseline.refreshMilliHz))
      return false;

    if (!m_intent.changeHdr &&
        observed.hdr != m_baseline.hdr)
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
};

} // namespace KODI::WINDOWING::WAYLAND
