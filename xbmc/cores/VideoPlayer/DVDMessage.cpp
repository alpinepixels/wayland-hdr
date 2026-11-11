/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDMessage.h"

#include "DVDDemuxers/DVDDemuxUtils.h"
#include "threads/Condition.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"
#include "utils/FlightRecorder.h"
#include "utils/MathUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <array>
#include <bit>
#include <limits>
#include <mutex>

using namespace std::chrono_literals;

class CDVDMsgGeneralSynchronizePriv
{
public:
  CDVDMsgGeneralSynchronizePriv(std::chrono::milliseconds timeout,
                                unsigned int sources,
                                uint64_t timelineGeneration,
                                uint64_t triggerIdentity,
                                CDVDMsgGeneralSynchronize::TriggerKind triggerKind)
    : sources(sources),
      m_timer(timeout),
      recording(KODI::UTILS::FlightRecorderProfileIsEnabled(
          KODI::UTILS::FlightRecorderProfile::AV_STARTUP_QUALIFICATION)),
      barrierIdentity(recording ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0),
      timelineGeneration(timelineGeneration),
      triggerIdentity(triggerIdentity),
      triggerKind(triggerKind)
  {
  }
  unsigned int sources;
  unsigned int reached = 0;
  CCriticalSection section;
  XbmcThreads::ConditionVariable condition;
  XbmcThreads::EndTime<> m_timer;
  const bool recording;
  const uint64_t barrierIdentity;
  const uint64_t timelineGeneration;
  const uint64_t triggerIdentity;
  const CDVDMsgGeneralSynchronize::TriggerKind triggerKind;
};

namespace
{
std::array<uint64_t, 12> MakeBarrierFacts(
    const CDVDMsgGeneralSynchronize::WaitSnapshot& snapshot) noexcept
{
  const auto clampMs = [](std::chrono::milliseconds value)
  {
    return static_cast<uint64_t>(
        std::clamp<int64_t>(value.count(), 0, std::numeric_limits<uint32_t>::max()));
  };
  const uint64_t requestedMs = clampMs(snapshot.requestedWait);
  const uint64_t globalRemainingMs = clampMs(snapshot.globalTimeRemaining);
  // facts[5] is the required participant count and mask. facts[6] carries the pre-entry mask;
  // facts[8] carries the exit arrival count in its high 32 bits and the exact mask in low bits.
  return {snapshot.barrierIdentity,
          snapshot.waitIdentity,
          snapshot.timelineGeneration,
          snapshot.triggerIdentity,
          static_cast<uint16_t>(snapshot.triggerKind),
          (static_cast<uint64_t>(std::popcount(snapshot.requiredParticipants)) << 32) |
              snapshot.requiredParticipants,
          snapshot.reachedBefore,
          snapshot.reachedAtEntry,
          (static_cast<uint64_t>(std::popcount(snapshot.reachedAtExit)) << 32) |
              snapshot.reachedAtExit,
          snapshot.participant,
          (requestedMs << 32) | globalRemainingMs,
          snapshot.waitStartMonotonicNs};
}

void RecordBarrierEvent(KODI::UTILS::FlightEvent event,
                        uint16_t result,
                        const CDVDMsgGeneralSynchronize::WaitSnapshot& snapshot) noexcept
{
  KODI::UTILS::RecordFlightEvent(
      KODI::UTILS::FlightComponent::AUDIO_CLOCK, event, result,
      static_cast<uint16_t>(KODI::UTILS::FlightAvStartupReason::AUDIO_SYNC_BARRIER),
      MakeBarrierFacts(snapshot));
}
} // namespace

/**
 * CDVDMsgGeneralSynchronize --- GENERAL_SYNCRONIZR
 */
CDVDMsgGeneralSynchronize::CDVDMsgGeneralSynchronize(std::chrono::milliseconds timeout,
                                                     unsigned int sources,
                                                     uint64_t timelineGeneration,
                                                     uint64_t triggerIdentity,
                                                     TriggerKind triggerKind)
  : CDVDMsg(GENERAL_SYNCHRONIZE),
    m_p(new CDVDMsgGeneralSynchronizePriv(
        timeout, sources, timelineGeneration, triggerIdentity, triggerKind))
{
  if (m_p->recording)
  {
    WaitSnapshot snapshot;
    snapshot.barrierIdentity = m_p->barrierIdentity;
    snapshot.timelineGeneration = m_p->timelineGeneration;
    snapshot.triggerIdentity = m_p->triggerIdentity;
    snapshot.triggerKind = m_p->triggerKind;
    snapshot.requiredParticipants = m_p->sources;
    snapshot.requestedWait = timeout;
    RecordBarrierEvent(KODI::UTILS::FlightEvent::ADMIT, 0, snapshot);
  }
}

CDVDMsgGeneralSynchronize::~CDVDMsgGeneralSynchronize()
{
  m_p->condition.notifyAll();

  delete m_p;
}

bool CDVDMsgGeneralSynchronize::Wait(std::chrono::milliseconds timeout,
                                     unsigned int source,
                                     WaitSnapshot* diagnosticSnapshot)
{
  WaitSnapshot snapshot;
  snapshot.barrierIdentity = m_p->barrierIdentity;
  snapshot.waitIdentity = m_p->recording ? KODI::UTILS::NextFlightDiagnosticIdentity() : 0;
  snapshot.timelineGeneration = m_p->timelineGeneration;
  snapshot.triggerIdentity = m_p->triggerIdentity;
  snapshot.triggerKind = m_p->triggerKind;
  snapshot.requiredParticipants = m_p->sources;
  snapshot.participant = source;
  snapshot.requestedWait = timeout;
  snapshot.waitStartMonotonicNs = m_p->recording ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;

  bool result = true;
  {
    std::unique_lock lock(m_p->section);

    XbmcThreads::EndTime<> timer{timeout};
    snapshot.reachedBefore = m_p->reached;

    m_p->reached |= (source & m_p->sources);
    if ((m_p->sources & SYNCSOURCE_ANY) && source)
      m_p->reached |= SYNCSOURCE_ANY;
    snapshot.reachedAtEntry = m_p->reached;

    m_p->condition.notifyAll();

    while (m_p->reached != m_p->sources)
    {
      timeout = std::min(m_p->m_timer.GetTimeLeft(), timer.GetTimeLeft());
      if (m_p->condition.wait(lock, timeout))
        continue;

      if (m_p->m_timer.IsTimePast())
      {
        CLog::Log(LOGDEBUG, "CDVDMsgGeneralSynchronize - global timeout");
        snapshot.outcome = WaitOutcome::GLOBAL_TIMEOUT;
        break; // global timeout, we are done
      }
      if (timer.IsTimePast())
      {
        result = false;
        snapshot.outcome = WaitOutcome::LOCAL_TIMEOUT;
        break; /* request timeout, should be retried */
      }
    }
    if (m_p->reached == m_p->sources)
      snapshot.outcome = WaitOutcome::ALL_PARTICIPANTS_ARRIVED;
    snapshot.reachedAtExit = m_p->reached;
    snapshot.globalTimeRemaining = m_p->m_timer.GetTimeLeft();
  }

  if (diagnosticSnapshot)
    *diagnosticSnapshot = snapshot;

  if (m_p->recording)
  {
    // The entry event is emitted only when this participant first reaches the barrier. A
    // retry that observes the same unchanged mask is represented by its outcome/requeue only.
    if ((snapshot.reachedBefore & source) != (snapshot.reachedAtEntry & source))
      RecordBarrierEvent(KODI::UTILS::FlightEvent::STATE, 1, snapshot); // participant entered
    RecordBarrierEvent(result ? KODI::UTILS::FlightEvent::COMPLETE
                              : KODI::UTILS::FlightEvent::DEFER,
                       static_cast<uint16_t>(snapshot.outcome), snapshot);
  }
  return result;
}

void CDVDMsgGeneralSynchronize::Wait(std::atomic<bool>& abort, unsigned int source)
{
  while (true)
  {
    WaitSnapshot snapshot;
    if (Wait(100ms, source, m_p->recording ? &snapshot : nullptr))
      return;
    if (abort)
    {
      RecordWaitDisposition(snapshot, WaitDisposition::ABORTED);
      return;
    }
    RecordWaitDisposition(snapshot, WaitDisposition::INTERNAL_RETRY);
  }
}

void CDVDMsgGeneralSynchronize::RecordWaitDisposition(const WaitSnapshot& snapshot,
                                                      WaitDisposition disposition) const noexcept
{
  if (!m_p->recording)
    return;
  const auto event = disposition == WaitDisposition::ABORTED ? KODI::UTILS::FlightEvent::REJECT
                                                             : KODI::UTILS::FlightEvent::TRANSFER;
  RecordBarrierEvent(event, static_cast<uint16_t>(disposition), snapshot);
}

/**
 * CDVDMsgDemuxerPacket --- DEMUXER_PACKET
 */
CDVDMsgDemuxerPacket::CDVDMsgDemuxerPacket(DemuxPacket* packet, bool drop) : CDVDMsg(DEMUXER_PACKET)
{
  m_packet = packet;
  m_drop = drop;
}

CDVDMsgDemuxerPacket::~CDVDMsgDemuxerPacket()
{
  if (m_packet)
    CDVDDemuxUtils::FreeDemuxPacket(m_packet);
}

unsigned int CDVDMsgDemuxerPacket::GetPacketSize()
{
  if (m_packet)
    return m_packet->iSize;
  else
    return 0;
}
