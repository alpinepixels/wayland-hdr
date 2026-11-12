/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LayeredRecoveryQualification.h"
#include "SourceContributorIdentity.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>

/*! \brief Display-position association for a packed two-layer source.
 *
 * A packed profile 7 access unit carries one base-layer and one
 * enhancement-layer picture. Dolby requires both layers to share GOP structure
 * and picture order, so the two pictures of one access unit are displayed
 * together and the source packet identity is also the association identity.
 *
 * Some streams break that requirement: the base layer is coded in display
 * order while the enhancement layer is reordered. The enhancement decoder then
 * emits pictures in display order, each still carrying the identity of the
 * access unit it was decoded from, and that identity names a base-layer picture
 * from a different display position.
 *
 * This tracker belongs to the enhancement decoder, which is the only owner
 * that sees both the submission order and the output order of the layer. It
 * answers one question per decoded enhancement picture: which base-layer
 * access unit is displayed with it. While the layers agree the answer is the
 * picture's own source packet and nothing changes.
 *
 * Scope is deliberately narrow. It tracks only while base-layer access units
 * arrive with strictly increasing presentation times, i.e. base-layer coded
 * order is display order, so the n-th submitted access unit is the n-th
 * displayed base-layer picture. Timestamps are used for that ordering fact
 * only; they are never an association key. Any other structure leaves the
 * source packet identity as the association, exactly as before.
 *
 * Enhancement pictures that the decoder will not output after a flush (pictures
 * ahead of the first random access point, and RASL pictures of a CRA/BLA that
 * starts decoding) are predicted from the same packet facts that drive
 * LayeredRecoveryQualification. Each one removes the earliest unassigned
 * base-layer position, because such pictures precede every picture the decoder
 * still holds in output order.
 */
class LayeredDisplayAssociation
{
public:
  enum class State : uint8_t
  {
    //! Tracking; every association so far equals the source packet identity.
    OBSERVING,
    //! Tracking; at least one association differs from the source packet.
    DIVERGED,
    //! Not tracking until the next decoder flush. Source packet identity is
    //! the association.
    PASS_THROUGH,
  };

  enum class Reason : uint8_t
  {
    NONE,
    FACTS_UNAVAILABLE,
    BASE_LAYER_REORDERED,
    EPOCH_CHANGED_WITHOUT_FLUSH,
    UNEXPECTED_OUTPUT,
    OUTPUT_MISSING,
    POSITION_UNDERFLOW,
    STREAM_UNSUPPORTED,
  };

  enum class Outcome : uint8_t
  {
    //! Not tracking; caller uses the source packet identity.
    PASS_THROUGH,
    //! Tracking continues.
    TRACKED,
    //! Tracking stopped before any association differed. Nothing to undo.
    DISENGAGED,
    //! Tracking stopped after associations differed. Already delivered
    //! associations cannot be reconciled with source packet identity, so the
    //! caller must fail closed.
    INTEGRITY_LOST,
  };

  struct SubmitResult
  {
    Outcome outcome{Outcome::PASS_THROUGH};
    Reason reason{Reason::NONE};
    //! Valid when a base-layer position was declared to have no enhancement
    //! picture as a result of this submission.
    SourceContributorIdentity unavailablePosition;
    bool divergedNow{false};
  };

  struct OutputResult
  {
    Outcome outcome{Outcome::PASS_THROUGH};
    Reason reason{Reason::NONE};
    //! The base-layer access unit displayed with this enhancement picture.
    SourceContributorIdentity association;
    bool divergedNow{false};
  };

  //! Slack added to the decoder's own output lead before an enhancement
  //! picture that has not been output is treated as lost.
  static constexpr std::size_t OUTPUT_LEAD_MARGIN = 16;
  //! Bound for positions declared unavailable but not yet retired.
  static constexpr std::size_t MAXIMUM_UNAVAILABLE_POSITIONS = 64;

  /*! \brief The enhancement decoder was flushed; start a new tracking period. */
  void Restart() noexcept
  {
    m_positions.clear();
    m_awaitingOutput.clear();
    m_unavailable.clear();
    m_state = m_streamUnsupported ? State::PASS_THROUGH : State::OBSERVING;
    m_epoch = 0;
    m_submitted = 0;
    m_hasLastPts = false;
    m_lastPts = 0;
    m_anchorSeen = false;
    m_leadingPicturesUnavailable = false;
  }

  /*! \brief The primary decoder epoch changed.
   *
   * A change that follows a flush simply names the new period. A change while
   * pictures are in flight leaves the enhancement decoder in a state this
   * tracker did not observe from a flush, so it stops.
   */
  [[nodiscard]] SubmitResult OnEpochChanged(uint32_t epoch) noexcept
  {
    if (m_state == State::PASS_THROUGH || epoch == m_epoch)
      return {};
    if (m_submitted == 0)
    {
      m_epoch = epoch;
      return {};
    }
    return {Stop(Reason::EPOCH_CHANGED_WITHOUT_FLUSH), Reason::EPOCH_CHANGED_WITHOUT_FLUSH, {}, false};
  }

  /*! \brief One filtered enhancement access unit is about to enter the decoder.
   *
   * \param identity source packet of the access unit
   * \param epoch primary decoder epoch carried by the packet
   * \param hasPts whether the access unit has a presentation time
   * \param pts presentation time of the access unit (base-layer display time)
   * \param fact the recovery fact recorded for this filtered access unit
   */
  [[nodiscard]] SubmitResult OnSubmitted(const SourceContributorIdentity& identity,
                                         uint32_t epoch,
                                         bool hasPts,
                                         int64_t pts,
                                         const LayeredRecoveryFact& fact) noexcept
  {
    if (m_state == State::PASS_THROUGH)
      return {};

    if (m_submitted == 0)
      m_epoch = epoch;
    else if (epoch != m_epoch)
      return {Stop(Reason::EPOCH_CHANGED_WITHOUT_FLUSH), Reason::EPOCH_CHANGED_WITHOUT_FLUSH, {}, false};

    const uint8_t nalType = fact.firstVclNalType;
    if (!identity.IsValid() || !hasPts || nalType > 31)
      return {Stop(Reason::FACTS_UNAVAILABLE), Reason::FACTS_UNAVAILABLE, {}, false};

    // Base-layer coded order must be display order for the n-th submitted
    // access unit to be the n-th displayed base-layer picture.
    if (m_hasLastPts && pts <= m_lastPts)
      return {Stop(Reason::BASE_LAYER_REORDERED), Reason::BASE_LAYER_REORDERED, {}, false};
    m_hasLastPts = true;
    m_lastPts = pts;

    ++m_submitted;
    m_positions.push_back(identity);

    if (!WillBeOutput(fact))
    {
      const SourceContributorIdentity position = m_positions.front();
      m_positions.pop_front();
      if (m_unavailable.size() >= MAXIMUM_UNAVAILABLE_POSITIONS)
        m_unavailable.pop_front();
      m_unavailable.push_back(position);
      const bool divergedNow = position != identity && m_state == State::OBSERVING;
      if (divergedNow)
        m_state = State::DIVERGED;
      return {Outcome::TRACKED, Reason::NONE, position, divergedNow};
    }

    m_awaitingOutput.push_back({identity, m_submitted});
    return {Outcome::TRACKED, Reason::NONE, {}, false};
  }

  /*! \brief The decoder output one enhancement picture.
   *
   * \param sourcePacket the access unit the picture was decoded from
   * \param epoch primary decoder epoch carried by the picture
   * \param decoderOutputLead the decoder's own reorder/delay bound
   */
  [[nodiscard]] OutputResult OnOutput(const SourceContributorIdentity& sourcePacket,
                                      uint32_t epoch,
                                      std::size_t decoderOutputLead) noexcept
  {
    if (m_state == State::PASS_THROUGH || m_submitted == 0)
      return {Outcome::PASS_THROUGH, Reason::NONE, sourcePacket, false};
    if (epoch != m_epoch)
      return Stopped(Reason::EPOCH_CHANGED_WITHOUT_FLUSH, sourcePacket);

    const auto awaited =
        std::find_if(m_awaitingOutput.begin(), m_awaitingOutput.end(),
                     [&sourcePacket](const Awaited& entry) { return entry.identity == sourcePacket; });
    // A picture predicted as not output, or one never submitted, arrived.
    if (awaited == m_awaitingOutput.end())
      return Stopped(Reason::UNEXPECTED_OUTPUT, sourcePacket);
    const uint64_t ordinal = awaited->ordinal;
    m_awaitingOutput.erase(awaited);

    // A picture submitted far ahead of this one is still not output: the
    // decoder discarded something this tracker did not predict, and every
    // later position would be assigned one picture early.
    if (!m_awaitingOutput.empty() &&
        m_awaitingOutput.front().ordinal + decoderOutputLead + OUTPUT_LEAD_MARGIN < ordinal)
    {
      return Stopped(Reason::OUTPUT_MISSING, sourcePacket);
    }

    if (m_positions.empty())
      return Stopped(Reason::POSITION_UNDERFLOW, sourcePacket);

    const SourceContributorIdentity association = m_positions.front();
    m_positions.pop_front();
    const bool divergedNow = association != sourcePacket && m_state == State::OBSERVING;
    if (divergedNow)
      m_state = State::DIVERGED;
    return {Outcome::TRACKED, Reason::NONE, association, divergedNow};
  }

  /*! \brief Whether this base-layer position has no enhancement picture.
   *
   * Authoritative only once associations differ from source packets; before
   * that the per-packet recovery facts describe the same pictures.
   */
  [[nodiscard]] bool IsPositionUnavailable(const SourceContributorIdentity& position) const noexcept
  {
    return m_state == State::DIVERGED &&
           std::find(m_unavailable.cbegin(), m_unavailable.cend(), position) != m_unavailable.cend();
  }

  void ForgetPosition(const SourceContributorIdentity& position) noexcept
  {
    const auto it = std::find(m_unavailable.begin(), m_unavailable.end(), position);
    if (it != m_unavailable.end())
      m_unavailable.erase(it);
  }

  [[nodiscard]] State GetState() const noexcept { return m_state; }
  [[nodiscard]] bool IsDiverged() const noexcept { return m_state == State::DIVERGED; }
  [[nodiscard]] bool IsStreamUnsupported() const noexcept { return m_streamUnsupported; }
  [[nodiscard]] std::size_t UnassignedPositions() const noexcept { return m_positions.size(); }

  [[nodiscard]] static constexpr const char* StateName(State state) noexcept
  {
    switch (state)
    {
      case State::OBSERVING:
        return "OBSERVING";
      case State::DIVERGED:
        return "DIVERGED";
      case State::PASS_THROUGH:
        return "PASS_THROUGH";
    }
    return "PASS_THROUGH";
  }

  [[nodiscard]] static constexpr const char* ReasonName(Reason reason) noexcept
  {
    switch (reason)
    {
      case Reason::NONE:
        return "NONE";
      case Reason::FACTS_UNAVAILABLE:
        return "FACTS_UNAVAILABLE";
      case Reason::BASE_LAYER_REORDERED:
        return "BASE_LAYER_REORDERED";
      case Reason::EPOCH_CHANGED_WITHOUT_FLUSH:
        return "EPOCH_CHANGED_WITHOUT_FLUSH";
      case Reason::UNEXPECTED_OUTPUT:
        return "UNEXPECTED_OUTPUT";
      case Reason::OUTPUT_MISSING:
        return "OUTPUT_MISSING";
      case Reason::POSITION_UNDERFLOW:
        return "POSITION_UNDERFLOW";
      case Reason::STREAM_UNSUPPORTED:
        return "STREAM_UNSUPPORTED";
    }
    return "NONE";
  }

private:
  struct Awaited
  {
    SourceContributorIdentity identity;
    uint64_t ordinal{0};
  };

  [[nodiscard]] static constexpr bool IsHevcIrapVcl(uint8_t nalType) noexcept
  {
    return nalType >= 16 && nalType <= 23;
  }

  [[nodiscard]] static constexpr bool IsHevcBlaVcl(uint8_t nalType) noexcept
  {
    return nalType >= 16 && nalType <= 18;
  }

  /*! \brief Whether the flushed decoder will output this picture. */
  [[nodiscard]] bool WillBeOutput(const LayeredRecoveryFact& fact) noexcept
  {
    const uint8_t nalType = fact.firstVclNalType;
    if (IsHevcIrapVcl(nalType))
    {
      // A CRA that starts decoding, and every BLA, has NoRaslOutputFlag set:
      // its RASL pictures are not output.
      m_leadingPicturesUnavailable = IsHevcBlaVcl(nalType) || (!m_anchorSeen && IsHevcCraVcl(nalType));
      // An IDR that the splitter qualified as not recoverable cannot start
      // decoding; it is treated like any other picture ahead of the anchor.
      if (!m_anchorSeen &&
          fact.qualification == LayeredRecoveryQualification::NOT_RECOVERY_ELIGIBLE)
      {
        m_leadingPicturesUnavailable = false;
        return false;
      }
      m_anchorSeen = true;
      return true;
    }

    if (!m_anchorSeen)
      return false;

    if (IsHevcRaslVcl(nalType))
      return !m_leadingPicturesUnavailable;

    // RADL pictures keep the leading-picture region open; any trailing
    // picture closes it.
    if (IsHevcPostCraNonLeadingVcl(nalType))
      m_leadingPicturesUnavailable = false;
    return true;
  }

  [[nodiscard]] Outcome Stop(Reason reason) noexcept
  {
    const bool diverged = m_state == State::DIVERGED;
    static_cast<void>(reason);
    if (diverged)
      m_streamUnsupported = true;
    m_state = State::PASS_THROUGH;
    m_positions.clear();
    m_awaitingOutput.clear();
    m_unavailable.clear();
    return diverged ? Outcome::INTEGRITY_LOST : Outcome::DISENGAGED;
  }

  [[nodiscard]] OutputResult Stopped(Reason reason,
                                     const SourceContributorIdentity& sourcePacket) noexcept
  {
    return {Stop(reason), reason, sourcePacket, false};
  }

  std::deque<SourceContributorIdentity> m_positions;
  std::deque<Awaited> m_awaitingOutput;
  std::deque<SourceContributorIdentity> m_unavailable;
  State m_state{State::OBSERVING};
  uint32_t m_epoch{0};
  uint64_t m_submitted{0};
  int64_t m_lastPts{0};
  bool m_hasLastPts{false};
  bool m_anchorSeen{false};
  bool m_leadingPicturesUnavailable{false};
  //! Survives flushes: once a tracking period lost integrity after diverging,
  //! this stream is not one this tracker can associate exactly.
  bool m_streamUnsupported{false};
};
