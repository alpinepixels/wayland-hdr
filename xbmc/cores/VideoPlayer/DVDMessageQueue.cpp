/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDMessageQueue.h"

#include "cores/VideoPlayer/Interface/DemuxPacket.h"
#include "cores/VideoPlayer/Interface/TimingConstants.h"
#include "utils/FlightRecorder.h"
#include "utils/log.h"

#include <math.h>
#include <mutex>

using namespace std::chrono_literals;

CDVDMessageQueue::CDVDMessageQueue(const std::string &owner) : m_hEvent(true), m_owner(owner)
{
  m_iDataSize     = 0;
  m_bInitialized = false;

  m_TimeBack = DVD_NOPTS_VALUE;
  m_TimeFront = DVD_NOPTS_VALUE;
  m_TimeSize = 1.0 / 4.0; /* 4 seconds */
  m_iMaxDataSize = 0;
}

CDVDMessageQueue::~CDVDMessageQueue()
{
  // remove all remaining messages
  Flush(CDVDMsg::NONE);
}

void CDVDMessageQueue::Init()
{
  m_iDataSize = 0;
  m_bAbortRequest = false;
  m_bInitialized = true;
  m_TimeBack = DVD_NOPTS_VALUE;
  m_TimeFront = DVD_NOPTS_VALUE;
  m_drain = false;
}

void CDVDMessageQueue::Flush(CDVDMsg::Message type)
{
  std::unique_lock lock(m_section);

  m_messages.remove_if([type](const DVDMessageListItem &item){
    return type == CDVDMsg::NONE || item.message->IsType(type);
  });

  m_prioMessages.remove_if([type](const DVDMessageListItem &item){
    return type == CDVDMsg::NONE || item.message->IsType(type);
  });

  if (type == CDVDMsg::DEMUXER_PACKET ||  type == CDVDMsg::NONE)
  {
    m_iDataSize = 0;
    m_TimeBack = DVD_NOPTS_VALUE;
    m_TimeFront = DVD_NOPTS_VALUE;
  }
  NotifyCapacityLocked();
}

void CDVDMessageQueue::Abort()
{
  std::unique_lock lock(m_section);

  m_bAbortRequest = true;

  // inform waiter for abort action
  m_hEvent.Set();
  NotifyCapacityLocked();
}

void CDVDMessageQueue::SetCapacityObserver(CEvent* event)
{
  std::unique_lock lock(m_section);
  m_capacityObserver = event;
  NotifyCapacityLocked();
}

void CDVDMessageQueue::End()
{
  std::unique_lock lock(m_section);

  Flush(CDVDMsg::NONE);

  m_bInitialized = false;
  m_iDataSize = 0;
  m_bAbortRequest = false;
  NotifyCapacityLocked();
}

MsgQueueReturnCode CDVDMessageQueue::Put(const std::shared_ptr<CDVDMsg>& pMsg, int priority)
{
  return Put(pMsg, priority, true, true);
}

MsgQueueReturnCode CDVDMessageQueue::PutIfInitialized(const std::shared_ptr<CDVDMsg>& pMsg,
                                                      int priority)
{
  return Put(pMsg, priority, true, false);
}

MsgQueueReturnCode CDVDMessageQueue::PutBack(const std::shared_ptr<CDVDMsg>& pMsg, int priority)
{
  return Put(pMsg, priority, false, true);
}

MsgQueueReturnCode CDVDMessageQueue::Put(const std::shared_ptr<CDVDMsg>& pMsg,
                                         int priority,
                                         bool front,
                                         bool warnIfNotInitialized)
{
  std::unique_lock lock(m_section);

  if (!m_bInitialized)
  {
    if (warnIfNotInitialized)
      CLog::Log(LOGWARNING, "CDVDMessageQueue({})::Put MSGQ_NOT_INITIALIZED", m_owner);
    return MSGQ_NOT_INITIALIZED;
  }
  if (!pMsg)
  {
    CLog::Log(LOGFATAL, "CDVDMessageQueue({})::Put MSGQ_INVALID_MSG", m_owner);
    return MSGQ_INVALID_MSG;
  }

  // Replacement admission must not succeed after this queue has been aborted.
  if (pMsg->IsType(CDVDMsg::PLAYER_OPENFILE) && m_bAbortRequest)
    return MSGQ_ABORT;

  if (priority > 0)
  {
    int prio = priority;
    if (!front)
      prio++;

    auto it = std::find_if(m_prioMessages.begin(), m_prioMessages.end(),
                           [prio](const DVDMessageListItem &item){
                             return prio <= item.priority;
                           });
    m_prioMessages.emplace(it, pMsg, priority);
  }
  else
  {
    if (m_messages.empty())
    {
      m_iDataSize = 0;
      m_TimeBack = DVD_NOPTS_VALUE;
      m_TimeFront = DVD_NOPTS_VALUE;
    }

    if (front)
      m_messages.emplace_front(pMsg, priority);
    else
      m_messages.emplace_back(pMsg, priority);
  }

  if (pMsg->IsType(CDVDMsg::DEMUXER_PACKET) && priority == 0)
  {
    DemuxPacket* packet = static_cast<CDVDMsgDemuxerPacket*>(pMsg.get())->GetPacket();
    if (packet)
    {
      m_iDataSize += packet->iSize;
      if (front)
        UpdateTimeFront();
      else
        UpdateTimeBack();
    }
  }

  // inform waiter for new packet
  m_hEvent.Set();

  return MSGQ_OK;
}

MsgQueueReturnCode CDVDMessageQueue::Get(std::shared_ptr<CDVDMsg>& pMsg,
                                         std::chrono::milliseconds timeout,
                                         int& priority)
{
  const auto started = std::chrono::steady_clock::now();
  std::unique_lock lock(m_section);

  int ret = 0;

  if (!m_bInitialized)
  {
    CLog::Log(LOGFATAL, "CDVDMessageQueue({})::Get MSGQ_NOT_INITIALIZED", m_owner);
    return MSGQ_NOT_INITIALIZED;
  }

  while (!m_bAbortRequest)
  {
    std::list<DVDMessageListItem> &msgs = (priority > 0 || !m_prioMessages.empty()) ? m_prioMessages : m_messages;

    if (!msgs.empty() && (msgs.back().priority >= priority || m_drain))
    {
      DVDMessageListItem& item(msgs.back());
      priority = item.priority;

      if (item.message->IsType(CDVDMsg::DEMUXER_PACKET) && item.priority == 0)
      {
        DemuxPacket* packet =
            std::static_pointer_cast<CDVDMsgDemuxerPacket>(item.message)->GetPacket();
        if (packet)
        {
          m_iDataSize -= packet->iSize;
        }
      }

      pMsg = std::move(item.message);
      msgs.pop_back();
      UpdateTimeBack();
      NotifyCapacityLocked();
      ret = MSGQ_OK;
      break;
    }
    else
    {
      // Ordinary packets can signal this event without satisfying a priority-only
      // read. Preserve the original wait budget across those wakes rather than
      // granting a new timeout on each notification.
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - started);
      if (elapsed >= timeout)
      {
        ret = MSGQ_TIMEOUT;
        break;
      }

      m_hEvent.Reset();
      lock.unlock();
      m_hEvent.Wait(timeout - elapsed);
      lock.lock();
      // Recheck eligible messages and abort under the queue lock before deciding
      // that the budget expired, including a wake racing the end of the wait.
    }
  }

  if (m_bAbortRequest)
    return MSGQ_ABORT;

  return (MsgQueueReturnCode)ret;
}

MsgQueueActivityResult CDVDMessageQueue::WaitForActivity(
    int priority,
    CEvent& externalEvent1,
    CEvent& externalEvent2)
{
  std::unique_lock lock(m_section);

  for (;;)
  {
    if (!m_bInitialized)
      return MsgQueueActivityResult::NOT_INITIALIZED;

    if (m_bAbortRequest)
      return MsgQueueActivityResult::ABORT;

    std::list<DVDMessageListItem>& msgs =
        (priority > 0 || !m_prioMessages.empty())
            ? m_prioMessages
            : m_messages;

    if (!msgs.empty() &&
        (msgs.back().priority >= priority || m_drain))
    {
      return MsgQueueActivityResult::MESSAGE;
    }

    /*
     * Put()/Abort() also require m_section.
     *
     * Reset the manual queue event before releasing that lock and construct
     * the CEventGroup while still protected. This preserves queue wake
     * ordering while CEventGroup protects set-before-wait external edges.
     */
    m_hEvent.Reset();

    CEvent* signaledEvent = nullptr;

    {
      XbmcThreads::CEventGroup activity{
          &m_hEvent,
          &externalEvent1,
          &externalEvent2};

      lock.unlock();
      signaledEvent = activity.wait();
      lock.lock();
    }

    /*
     * Lifecycle/control always outranks transport readiness.
     */
    if (m_bAbortRequest)
      return MsgQueueActivityResult::ABORT;

    std::list<DVDMessageListItem>& awakenedMsgs =
        (priority > 0 || !m_prioMessages.empty())
            ? m_prioMessages
            : m_messages;

    if (!awakenedMsgs.empty() &&
        (awakenedMsgs.back().priority >= priority || m_drain))
    {
      return MsgQueueActivityResult::MESSAGE;
    }

    /*
     * Cancellation outranks ordinary readiness if both occurred.
     */
    if (signaledEvent == &externalEvent2)
      return MsgQueueActivityResult::EXTERNAL_EVENT_2;

    if (externalEvent2.Signaled())
    {
      externalEvent2.Wait(
          std::chrono::milliseconds::zero());

      return MsgQueueActivityResult::EXTERNAL_EVENT_2;
    }

    if (signaledEvent == &externalEvent1)
      return MsgQueueActivityResult::EXTERNAL_EVENT_1;

    if (externalEvent1.Signaled())
    {
      externalEvent1.Wait(
          std::chrono::milliseconds::zero());

      return MsgQueueActivityResult::EXTERNAL_EVENT_1;
    }

    /*
     * m_hEvent may have been signaled by an ineligible low-priority queue
     * message. Loop without transport retry and without a timer.
     */
  }
}


std::optional<MsgQueueActivityResult> CDVDMessageQueue::WaitForActivityUntil(
    int priority,
    CEvent& externalEvent1,
    CEvent& externalEvent2,
    std::chrono::steady_clock::time_point deadline)
{
  std::unique_lock lock(m_section);

  for (;;)
  {
    if (!m_bInitialized)
      return MsgQueueActivityResult::NOT_INITIALIZED;

    if (m_bAbortRequest)
      return MsgQueueActivityResult::ABORT;

    std::list<DVDMessageListItem>& msgs =
        (priority > 0 || !m_prioMessages.empty())
            ? m_prioMessages
            : m_messages;

    if (!msgs.empty() &&
        (msgs.back().priority >= priority || m_drain))
    {
      return MsgQueueActivityResult::MESSAGE;
    }

    /*
     * Put()/Abort() also require m_section.
     *
     * Reset the manual queue event before releasing that lock and construct
     * the CEventGroup while still protected. This preserves queue wake
     * ordering while CEventGroup protects set-before-wait external edges.
     */
    m_hEvent.Reset();

    CEvent* signaledEvent = nullptr;

    {
      XbmcThreads::CEventGroup activity{
          &m_hEvent,
          &externalEvent1,
          &externalEvent2};

      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline)
        return std::nullopt;
      lock.unlock();
      signaledEvent = activity.wait(
          std::chrono::ceil<std::chrono::milliseconds>(deadline - now));
      lock.lock();
    }

    /*
     * Lifecycle/control always outranks transport readiness.
     */
    if (m_bAbortRequest)
      return MsgQueueActivityResult::ABORT;

    std::list<DVDMessageListItem>& awakenedMsgs =
        (priority > 0 || !m_prioMessages.empty())
            ? m_prioMessages
            : m_messages;

    if (!awakenedMsgs.empty() &&
        (awakenedMsgs.back().priority >= priority || m_drain))
    {
      return MsgQueueActivityResult::MESSAGE;
    }

    /*
     * Cancellation outranks ordinary readiness if both occurred.
     */
    if (signaledEvent == &externalEvent2)
      return MsgQueueActivityResult::EXTERNAL_EVENT_2;

    if (externalEvent2.Signaled())
    {
      externalEvent2.Wait(
          std::chrono::milliseconds::zero());

      return MsgQueueActivityResult::EXTERNAL_EVENT_2;
    }

    if (signaledEvent == &externalEvent1)
      return MsgQueueActivityResult::EXTERNAL_EVENT_1;

    if (externalEvent1.Signaled())
    {
      externalEvent1.Wait(
          std::chrono::milliseconds::zero());

      return MsgQueueActivityResult::EXTERNAL_EVENT_1;
    }

    if (!signaledEvent && std::chrono::steady_clock::now() >= deadline)
      return std::nullopt;
  }
}


void CDVDMessageQueue::UpdateTimeFront()
{
  if (!m_messages.empty())
  {
    auto &item = m_messages.front();
    if (item.message->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      DemuxPacket* packet =
          std::static_pointer_cast<CDVDMsgDemuxerPacket>(item.message)->GetPacket();
      if (packet)
      {
        if (packet->dts != DVD_NOPTS_VALUE)
          m_TimeFront = packet->dts;
        else if (packet->pts != DVD_NOPTS_VALUE)
          m_TimeFront = packet->pts;

        if (m_TimeBack == DVD_NOPTS_VALUE)
          m_TimeBack = m_TimeFront;
      }
    }
  }
}

void CDVDMessageQueue::UpdateTimeBack()
{
  if (!m_messages.empty())
  {
    auto &item = m_messages.back();
    if (item.message->IsType(CDVDMsg::DEMUXER_PACKET))
    {
      DemuxPacket* packet =
          std::static_pointer_cast<CDVDMsgDemuxerPacket>(item.message)->GetPacket();
      if (packet)
      {
        if (packet->dts != DVD_NOPTS_VALUE)
          m_TimeBack = packet->dts;
        else if (packet->pts != DVD_NOPTS_VALUE)
          m_TimeBack = packet->pts;

        if (m_TimeFront == DVD_NOPTS_VALUE)
          m_TimeFront = m_TimeBack;
      }
    }
  }
}

unsigned CDVDMessageQueue::GetPacketCount(CDVDMsg::Message type)
{
  std::unique_lock lock(m_section);

  if (!m_bInitialized)
    return 0;

  unsigned count = 0;
  for (const auto &item : m_messages)
  {
    if(item.message->IsType(type))
      count++;
  }
  for (const auto &item : m_prioMessages)
  {
    if(item.message->IsType(type))
      count++;
  }

  return count;
}

bool CDVDMessageQueue::HasPriorityMessages() const
{
  std::unique_lock lock(m_section);

  return m_bInitialized && !m_prioMessages.empty();
}

void CDVDMessageQueue::WaitUntilEmpty()
{
  {
    std::unique_lock lock(m_section);
    m_drain = true;
  }

  CLog::Log(LOGINFO, "CDVDMessageQueue({})::WaitUntilEmpty", m_owner);
  const uint64_t triggerIdentity = KODI::UTILS::FlightRecorderProfileIsEnabled(
                                       KODI::UTILS::FlightRecorderProfile::AV_STARTUP_QUALIFICATION)
                                       ? KODI::UTILS::NextFlightDiagnosticIdentity()
                                       : 0;
  auto msg = std::make_shared<CDVDMsgGeneralSynchronize>(
      40s, SYNCSOURCE_ANY, 0, triggerIdentity,
      CDVDMsgGeneralSynchronize::TriggerKind::MESSAGE_QUEUE_DRAIN);
  Put(msg);
  msg->Wait(m_bAbortRequest, 0);

  {
    std::unique_lock lock(m_section);
    m_drain = false;
  }
}

int CDVDMessageQueue::GetLevel(bool dataLevel) const
{
  std::unique_lock lock(m_section);

  if (m_iDataSize > m_iMaxDataSize)
    return 100;
  if (m_iDataSize == 0)
    return 0;

  if (IsDataBased() || dataLevel)
  {
    return std::min(100, 100 * m_iDataSize / m_iMaxDataSize);
  }

  int level = std::min(100.0, ceil(100.0 * m_TimeSize * (m_TimeFront - m_TimeBack) / DVD_TIME_BASE ));

  // if we added lots of packets with NOPTS, make sure that the queue is not signalled empty
  if (level == 0 && m_iDataSize != 0)
  {
    CLog::Log(LOGDEBUG, "CDVDMessageQueue::GetLevel() - can't determine level");
    return 1;
  }

  return level;
}

double CDVDMessageQueue::GetTimeSize() const
{
  std::unique_lock lock(m_section);

  if (IsDataBased())
    return 0.0;
  else
    return (m_TimeFront - m_TimeBack) / DVD_TIME_BASE;
}

bool CDVDMessageQueue::IsDataBased() const
{
  std::unique_lock lock(m_section);

  return (m_TimeBack == DVD_NOPTS_VALUE  ||
          m_TimeFront == DVD_NOPTS_VALUE ||
          m_TimeFront <= m_TimeBack);
}
