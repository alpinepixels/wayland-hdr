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
#include <memory>
#include <mutex>
#include <poll.h>
#include <queue>
#include <thread>
#include <vector>

namespace wayland
{
class event_queue_t;
class display_t;
} // namespace wayland

struct wl_display;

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

enum class WaylandDisplayPollDisposition : uint8_t
{
  DISPATCH,
  DISPLAY_LOST,
  STOP,
  FATAL,
};

//! A prepared libwayland read that finalizes exactly once, including when read_events fails.
class CWaylandPreparedRead
{
public:
  explicit CWaylandPreparedRead(const wayland::display_t& display);
  ~CWaylandPreparedRead();

  CWaylandPreparedRead(const CWaylandPreparedRead&) = delete;
  CWaylandPreparedRead& operator=(const CWaylandPreparedRead&) = delete;

  void Read();

private:
  wl_display* m_display{};
  bool m_prepared{false};
};

enum class WaylandRoundtripPublishResult : uint8_t
{
  PUBLISHED,
  ADMISSION_CLOSED,
  REQUEST_ALREADY_PENDING,
  INVALID_REQUEST,
};

class IWaylandRoundtripRequest
{
public:
  virtual ~IWaylandRoundtripRequest() = default;
  virtual void Execute(wayland::display_t& display) = 0;
  virtual void Finish(bool succeeded) noexcept = 0;
};

//! Serializes roundtrip publication, owner take/completion, and shutdown admission closure.
class CWaylandRoundtripAdmission
{
public:
  [[nodiscard]] WaylandRoundtripPublishResult Publish(
      const std::shared_ptr<IWaylandRoundtripRequest>& request)
  {
    std::unique_lock lock(m_mutex);
    if (m_closed)
      return WaylandRoundtripPublishResult::ADMISSION_CLOSED;
    if (!request)
      return WaylandRoundtripPublishResult::INVALID_REQUEST;
    if (m_pending || m_inFlight)
      return WaylandRoundtripPublishResult::REQUEST_ALREADY_PENDING;
    m_pending = request;
    return WaylandRoundtripPublishResult::PUBLISHED;
  }

  [[nodiscard]] std::shared_ptr<IWaylandRoundtripRequest> TakePending()
  {
    std::unique_lock lock(m_mutex);
    if (m_closed || !m_pending || m_inFlight)
      return {};
    m_inFlight = std::move(m_pending);
    return m_inFlight;
  }

  void Complete(const std::shared_ptr<IWaylandRoundtripRequest>& request, bool succeeded) noexcept
  {
    bool completed{false};
    {
      std::unique_lock lock(m_mutex);
      if (request && m_inFlight == request)
      {
        m_inFlight.reset();
        completed = true;
      }
    }
    if (completed)
      request->Finish(succeeded);
  }

  //! Close admission and fail both queued and currently executing requests exactly once.
  void Close() noexcept
  {
    std::shared_ptr<IWaylandRoundtripRequest> pending;
    std::shared_ptr<IWaylandRoundtripRequest> inFlight;
    {
      std::unique_lock lock(m_mutex);
      m_closed = true;
      pending = std::move(m_pending);
      inFlight = std::move(m_inFlight);
    }
    if (pending)
      pending->Finish(false);
    if (inFlight)
      inFlight->Finish(false);
  }

  [[nodiscard]] bool IsClosed() const
  {
    std::unique_lock lock(m_mutex);
    return m_closed;
  }

private:
  mutable std::mutex m_mutex;
  bool m_closed{false};
  std::shared_ptr<IWaylandRoundtripRequest> m_pending;
  std::shared_ptr<IWaylandRoundtripRequest> m_inFlight;
};

constexpr WaylandDisplayPollDisposition ClassifyWaylandDisplayPollEvents(
    short displayEvents, short wakeEvents, bool stopRequested, bool ownerClosed) noexcept
{
  constexpr short pollErrors = POLLERR | POLLHUP | POLLNVAL;
  if ((wakeEvents & pollErrors) != 0 || (displayEvents & POLLNVAL) != 0)
    return WaylandDisplayPollDisposition::FATAL;

  // Orderly shutdown may ignore a compositor hangup, but it must never mask invalid descriptors
  // or a broken cancellation channel.
  if (stopRequested && ownerClosed)
    return WaylandDisplayPollDisposition::STOP;

  if ((displayEvents & (POLLERR | POLLHUP)) != 0)
    return WaylandDisplayPollDisposition::DISPLAY_LOST;

  return WaylandDisplayPollDisposition::DISPATCH;
}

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
  explicit CWaylandOwnerTaskExecutor(std::function<void()> wakeOwner,
                                     std::function<void()> connectionLost = {});
  ~CWaylandOwnerTaskExecutor();

  [[nodiscard]] WaylandOwnerTaskEnqueueResult Enqueue(WaylandOwnerTask task);
  void CloseAdmission();
  [[nodiscard]] size_t ExecuteBatch(size_t maximumTasks);
  //! Resolve accepted work without running protocol operations after connection loss.
  [[nodiscard]] size_t ReconcileBatch(size_t maximumTasks);
  //! Wait for an event-driven terminal count of accepted tasks. This must be called off-owner.
  [[nodiscard]] WaylandOwnerTaskWaitResult WaitForOutstandingTasks();
  [[nodiscard]] bool HasPendingTasks() const;
  [[nodiscard]] uint64_t OutstandingTaskCount() const;
  [[nodiscard]] WaylandOwnerTaskExecutorState GetState() const;
  [[nodiscard]] WaylandOwnerAdmissionSnapshot GetAdmissionSnapshot() const;

private:
  [[nodiscard]] size_t ProcessBatch(size_t maximumTasks, bool executeTasks);
  void CompleteOne();
  void WakeOwner() const;

  const std::function<void()> m_wakeOwner;
  const std::function<void()> m_connectionLost;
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
