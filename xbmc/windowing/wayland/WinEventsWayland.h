/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "../WinEvents.h"
#include "threads/CriticalSection.h"

#include <cstdint>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

namespace wayland
{
class event_queue_t;
class display_t;
} // namespace wayland

namespace KODI
{
namespace WINDOWING
{
namespace WAYLAND
{

enum class WaylandOwnerTaskEnqueueResult
{
  ACCEPTED,
  ADMISSION_CLOSED,
  OWNER_UNAVAILABLE,
  INVALID_TASK,
};

enum class WaylandOwnerTaskPurpose : uint8_t
{
  UNKNOWN,
  OUTPUT_RESTORATION,
  IMAGE_DESCRIPTION_PREPARATION,
  IMAGE_DESCRIPTION_RETIREMENT,
};

enum class WaylandOwnerTaskExecutorState
{
  RUNNING,
  CLOSING,
  CLOSED,
};

enum class WaylandOwnerTaskWaitResult
{
  ALREADY_IDLE,
  COMPLETE,
  WOULD_DEADLOCK,
};

enum class WaylandOwnerTaskWaitStatus
{
  NO_PENDING_TASKS,
  COMPLETE,
  OWNER_UNAVAILABLE,
  ADMISSION_CLOSED,
  WOULD_DEADLOCK,
};

struct WaylandOwnerTask
{
  std::function<void()> execute;
  // Called after execute throws. Both callables are required: callable destruction is not proof
  // that an accepted physical-resource obligation reached a terminal boundary.
  std::function<void()> reconcile;
  // Process-local identity and operation label are diagnostic only, never authority. The identity
  // is assigned by the owning executor at acceptance and conveys no resource-release authority.
  uint64_t requestIdentity{};
  WaylandOwnerTaskPurpose purpose{WaylandOwnerTaskPurpose::UNKNOWN};
  // Optional nonblocking notification after execution or reconciliation has published its
  // terminal observation. It runs on the designated owner thread and grants no authority.
  std::function<void()> completed{};
};

struct WaylandOwnerAcceptedRequest
{
  uint64_t identity{};
  WaylandOwnerTaskPurpose purpose{WaylandOwnerTaskPurpose::UNKNOWN};
};

struct WaylandOwnerAdmissionSnapshot
{
  uint64_t ownerIdentity{};
  WaylandOwnerTaskExecutorState state{WaylandOwnerTaskExecutorState::CLOSED};
  uint64_t outstandingRequests{};
  uint64_t queuedRequests{};
  uint64_t activeRequest{};
  WaylandOwnerTaskPurpose activePurpose{WaylandOwnerTaskPurpose::UNKNOWN};
  std::vector<WaylandOwnerAcceptedRequest> queuedRequestsDetails;
  uint64_t omittedQueuedIdentities{};
};

// Thread-confined execution with concurrent nonblocking admission. The owning Wayland message
// pump calls ExecuteBatch(); callers may only enqueue or close admission. No task body or
// reconciliation callback executes while m_mutex is held.
class CWaylandOwnerTaskExecutor
{
public:
  explicit CWaylandOwnerTaskExecutor(std::function<void()> wakeOwner);
  ~CWaylandOwnerTaskExecutor();

  [[nodiscard]] WaylandOwnerTaskEnqueueResult Enqueue(WaylandOwnerTask task);
  void CloseAdmission();
  [[nodiscard]] size_t ExecuteBatch(size_t maximumTasks);
  //! Wait for an event-driven terminal count of accepted tasks. This must be called off-owner.
  [[nodiscard]] WaylandOwnerTaskWaitResult WaitForOutstandingTasks();
  [[nodiscard]] bool HasPendingTasks() const;
  [[nodiscard]] uint64_t OutstandingTaskCount() const;
  [[nodiscard]] WaylandOwnerTaskExecutorState GetState() const;
  [[nodiscard]] WaylandOwnerAdmissionSnapshot GetAdmissionSnapshot() const;

private:
  void CompleteOne();
  void WakeOwner() const;

  const std::function<void()> m_wakeOwner;
  mutable std::mutex m_mutex;
  std::condition_variable m_tasksChanged;
  std::deque<WaylandOwnerTask> m_tasks;
  std::thread::id m_ownerThread;
  WaylandOwnerTaskExecutorState m_state{WaylandOwnerTaskExecutorState::RUNNING};
  uint64_t m_outstandingTasks{0};
  uint64_t m_nextTaskIdentity{1};
  uint64_t m_activeTaskIdentity{};
  WaylandOwnerTaskPurpose m_activeTaskPurpose{WaylandOwnerTaskPurpose::UNKNOWN};
};

class CWinEventsWayland : public IWinEvents
{
public:
  bool MessagePump() override;
  void MessagePush(XBMC_Event* ev);
  /// Write buffered messages to the compositor
  static void Flush();
  /// Do a roundtrip on the specified queue from the event processing thread
  static void RoundtripQueue(wayland::event_queue_t const& queue);
  /// Transfer one task to the current display's Wayland owner thread without waiting.
  [[nodiscard]] static WaylandOwnerTaskEnqueueResult EnqueueOwnerTask(WaylandOwnerTask task);
  //! Event-wait accepted owner work while keeping the message-pump lifetime leased.
  [[nodiscard]] static WaylandOwnerTaskWaitStatus WaitForOwnerTasks();
  //! Read-only snapshot of the still-live display owner's accepted task state.
  [[nodiscard]] static WaylandOwnerAdmissionSnapshot GetOwnerAdmissionSnapshot();

private:
  struct QueuedInputEvent
  {
    XBMC_Event event{};
    uint64_t diagnosticIdentity{};
    uint64_t arrivalMonotonicNs{};
    uint64_t keyRepeatOrdinal{};
  };
  friend class CWinSystemWayland;
  static void SetDisplay(wayland::display_t* display);

  CCriticalSection m_queueMutex;
  std::queue<QueuedInputEvent> m_queue;
};

} // namespace WAYLAND
} // namespace WINDOWING
} // namespace KODI
