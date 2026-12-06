/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDMessage.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"

#include <algorithm>
#include <atomic>
#include <list>
#include <chrono>
#include <mutex>
#include <optional>
#include <string>

struct DVDMessageListItem
{
  DVDMessageListItem(std::shared_ptr<CDVDMsg> msg, int prio) : message(std::move(msg))
  {
    priority = prio;
  }
  DVDMessageListItem() { priority = 0; }
  DVDMessageListItem(const DVDMessageListItem&) = delete;
  ~DVDMessageListItem() = default;

  DVDMessageListItem& operator=(const DVDMessageListItem&) = delete;

  std::shared_ptr<CDVDMsg> message;
  int priority;
};

enum MsgQueueReturnCode
{
  MSGQ_OK = 1,
  MSGQ_TIMEOUT = 0,
  MSGQ_ABORT = -1, // negative for legacy, not an error actually
  MSGQ_NOT_INITIALIZED = -2,
  MSGQ_INVALID_MSG = -3,
  MSGQ_OUT_OF_MEMORY = -4
};

enum class MsgQueueActivityResult
{
  MESSAGE,
  EXTERNAL_EVENT_1,
  EXTERNAL_EVENT_2,
  ABORT,
  NOT_INITIALIZED,
};

#define MSGQ_IS_ERROR(c)    (c < 0)

class CDVDMessageQueue
{
public:
  explicit CDVDMessageQueue(const std::string &owner);
  virtual ~CDVDMessageQueue();

  void Init();
  void Flush(CDVDMsg::Message message = CDVDMsg::DEMUXER_PACKET);
  void Abort();
  void End();

  MsgQueueReturnCode Put(const std::shared_ptr<CDVDMsg>& pMsg, int priority = 0);
  MsgQueueReturnCode PutIfInitialized(const std::shared_ptr<CDVDMsg>& pMsg, int priority = 0);
  MsgQueueReturnCode PutBack(const std::shared_ptr<CDVDMsg>& pMsg, int priority = 0);

  /**
   * msg,       message type from DVDMessage.h
   * timeout,   timeout in msec
   * priority,  minimum priority to get, outputs returned packets priority
   */
  MsgQueueReturnCode Get(std::shared_ptr<CDVDMsg>& pMsg,
                         std::chrono::milliseconds timeout,
                         int& priority);
  MsgQueueReturnCode Get(std::shared_ptr<CDVDMsg>& pMsg, std::chrono::milliseconds timeout)
  {
    int priority = 0;
    return Get(pMsg, timeout, priority);
  }

  /*!
   * \brief Wait for an eligible message or external activity.
   *
   * The queue's manual-reset event remains private; Reset and waiter
   * registration remain coordinated under m_section.
   */
  MsgQueueActivityResult WaitForActivity(
      int priority,
      CEvent& externalEvent1,
      CEvent& externalEvent2);

  /*!
   * \brief WaitForActivity() bounded by an exact deadline owned by the caller.
   * \return The activity, or std::nullopt when the deadline passed first.
   */
  std::optional<MsgQueueActivityResult> WaitForActivityUntil(
      int priority,
      CEvent& externalEvent1,
      CEvent& externalEvent2,
      std::chrono::steady_clock::time_point deadline);

  /*!
   * \brief Register the producer's capacity event.
   *
   * The queue sets it whenever its level can have fallen (a message was taken, flushed, aborted
   * or ended), so a producer waiting on IsFull() wakes when there is room instead of polling.
   * The owner of the event must clear it with SetCapacityObserver(nullptr) before destroying it.
   */
  void SetCapacityObserver(CEvent* event);

  int GetDataSize() const
  {
    std::unique_lock lock(m_section);
    return m_iDataSize;
  }
  double GetTimeSize() const;
  unsigned GetPacketCount(CDVDMsg::Message type);
  bool HasPriorityMessages() const;
  bool ReceivedAbortRequest() { return m_bAbortRequest; }
  void WaitUntilEmpty();

  // non messagequeue related functions
  bool IsFull() const { return GetLevel() == 100; }

  /*!
   * \brief Get the current queue level.
   *
   * \param dataLevel If true, return the data-based level.
   * \return Queue level as a percentage.
   */
  int GetLevel(bool dataLevel = false) const;

  void SetMaxDataSize(int iMaxDataSize) { m_iMaxDataSize = iMaxDataSize; }
  void SetMaxTimeSize(double sec) { m_TimeSize = 1.0 / sec; }
  int GetMaxDataSize() const { return m_iMaxDataSize; }
  double GetMaxTimeSize() const { return m_TimeSize; }
  bool IsInited() const { return m_bInitialized; }
  bool IsDataBased() const;

private:
  MsgQueueReturnCode Put(const std::shared_ptr<CDVDMsg>& pMsg,
                         int priority,
                         bool front,
                         bool warnIfNotInitialized);
  void UpdateTimeFront();
  void UpdateTimeBack();

  CEvent m_hEvent;
  CEvent* m_capacityObserver{nullptr};
  void NotifyCapacityLocked()
  {
    if (m_capacityObserver)
      m_capacityObserver->Set();
  }
  mutable CCriticalSection m_section;

  std::atomic<bool> m_bAbortRequest = false;
  bool m_bInitialized;
  bool m_drain = false;

  int m_iDataSize;
  double m_TimeFront;
  double m_TimeBack;
  double m_TimeSize;

  int m_iMaxDataSize;
  std::string m_owner;

  std::list<DVDMessageListItem> m_messages;
  std::list<DVDMessageListItem> m_prioMessages;
};
