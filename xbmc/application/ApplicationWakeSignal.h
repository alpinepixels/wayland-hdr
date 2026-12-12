/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>

#include "utils/FlightRecorder.h"
#include "utils/FlightOwnerCausality.h"

enum class ApplicationWakeReason : std::uint16_t
{
  UNSPECIFIED = 0,
  APP_INPUT = 1,
  GUI_STATE = 2,
  MESSAGE = 3,
  WAYLAND_INPUT = 4,
  FRAME_CALLBACK = 5,
  CALLBACK_INVALIDATED = 6,
  OUTPUT_ENVIRONMENT = 7,
  CLOSE = 8,
  PRESENTATION_FEEDBACK = 9,
  VIDEO_ADMISSION = 10,
  VIDEO_QUEUE_REPLENISHMENT = 11,
  GPU_COMPLETION = 12,
  SCRIPT_WORK = 13,
  PRESENTATION_CANDIDATE = 14,
  RENDER_MANAGER_MAINTENANCE = 15,
  RENDER_MANAGER_RETIREMENT = 16,
  OUTPUT_AUTHORITY_MAILBOX = 17, // Wake-only: drain after platform callbacks, not GUI/media work.
  PLAYER_CACHE_LEVEL = 18, // Routine percentage change, not a buffering transition.
  COUNT,
};

/**
 * Cross-thread work notification, not rendering or presentation permission.
 *
 * The application owner must first establish that all of its immediate work is
 * quiescent before using a wait. Taking a snapshot *before* that check and
 * testing the sequence under the same mutex as Notify prevents a missed wake.
 * The signal itself defines no pacing policy; callers choose whether and how
 * long to wait after checking their own authoritative work gates.
 */
class CApplicationWakeSignal
{
public:
  using Generation = std::uint64_t;
  using ReasonMask = std::uint32_t;

  static constexpr ReasonMask ReasonBit(ApplicationWakeReason reason) noexcept
  {
    const auto index = static_cast<std::uint16_t>(reason);
    return ReasonMask{1} << (index < REASON_COUNT ? index : 0);
  }

  //! WSI status checks may be prompted by compositor activity. Neither notification
  //! is itself evidence of a signaled native fence or of reusable image ownership.
  static constexpr ReasonMask WsiFenceObservationReasons() noexcept
  {
    return ReasonBit(ApplicationWakeReason::FRAME_CALLBACK) |
           ReasonBit(ApplicationWakeReason::PRESENTATION_FEEDBACK);
  }

  struct WaitResult
  {
    bool notified{};
    bool closedAtReturn{};
    Generation generationAtReturn{};
  };

  // Process-local diagnostic identity only. It does not confer ownership and is not persisted
  // as a cross-process identity; generation and source remain the correlation authority.
  [[nodiscard]] std::uint64_t DiagnosticInstanceIdentity() const noexcept
  {
    return m_diagnosticInstanceIdentity;
  }

  Generation Snapshot(Generation* guiWork = nullptr) const
  {
    std::lock_guard lock(m_mutex);
    if (guiWork)
      *guiWork = LatestGenerationLocked(GuiWorkReasons());
    return m_generation;
  }

  // A pure presentation wake does not invalidate a bounded GUI maintenance interval.
  // Unknown reasons are conservatively treated as GUI work. This does not change waiting.
  Generation SnapshotGuiWork() const
  {
    return SnapshotFor(GuiWorkReasons());
  }

  // Only for a composition whose current full compatibility traversal has
  // already reconciled routine cache-level notifications. The full GUI work
  // snapshot still gates traversal races and fresh submission adoption.
  Generation SnapshotGuiWorkExceptPlayerCacheLevel() const
  {
    return SnapshotFor(GuiWorkReasons() & ~ReasonBit(ApplicationWakeReason::PLAYER_CACHE_LEVEL));
  }

  // A reason set observes the latest global sequence published for any member.
  // Unknown work and closure invalidate every reason set conservatively. A snapshot
  // is not an acknowledgement: the caller must reconcile authoritative work before
  // replacing the observed generation. Use the same reason set (or an earlier global
  // snapshot) when comparing generations or registering a wait.
  Generation SnapshotFor(ReasonMask reasons) const
  {
    std::lock_guard lock(m_mutex);
    return LatestGenerationLocked(reasons);
  }

  struct ExactReasonObservation
  {
    Generation generation{};
    bool closed{};
    uint64_t relatedIdentity{};
    uint64_t dependencyTrace{};
  };

  //! Observe a notification domain without the unknown-work fallback used by waits.
  //! Closure is sampled under the same mutex. Neither the observation nor its
  //! generation establishes that an underlying resource has completed.
  [[nodiscard]] ExactReasonObservation ObserveExactReason(ApplicationWakeReason reason) const
  {
    std::lock_guard lock(m_mutex);
    const auto index = static_cast<std::size_t>(reason);
    return {index < REASON_COUNT ? m_reasonGenerations[index] : Generation{}, m_closed,
            index < REASON_COUNT ? m_reasonRelatedIdentities[index] : 0,
            index < REASON_COUNT ? m_reasonDependencyTraces[index] : 0};
  }

  //! A selective wait may consume only the exact reason returned by that wait,
  //! with no competing notification newer than its original pass snapshot.
  struct ExactDispatchBoundary
  {
    Generation returnedGeneration;
    Generation passGeneration;
  };

  //! Capture and consume one hint under the signal mutex, then reconcile outside
  //! it. A later notification is not acknowledged by an earlier wait return.
  template<typename Dispatch>
  bool DispatchExactReasonSince(ApplicationWakeReason reason,
                                Generation& lastObserved,
                                Dispatch&& dispatch,
                                std::optional<ExactDispatchBoundary> boundary = std::nullopt) const
  {
    Generation before;
    Generation through;
    {
      std::lock_guard lock(m_mutex);
      const auto index = static_cast<std::size_t>(reason);
      if (m_closed || index >= REASON_COUNT)
        return false;
      const auto generation = m_reasonGenerations[index];
      if (generation <= lastObserved ||
          (boundary &&
           (generation != boundary->returnedGeneration ||
            LatestGenerationLocked(~ReasonBit(reason)) > boundary->passGeneration)))
        return false;
      before = lastObserved;
      through = lastObserved = generation;
    }
    TraceDispatch(before, through, ReasonBit(reason), dispatch);
    return true;
  }

  //! Coalesce hints for one obligation without acknowledging unrelated reasons.
  //! Snapshot all matching generations under the same lock. A new notification
  //! during the dispatch remains pending; dispatch is always outside the lock.
  template<typename Dispatch>
  bool DispatchReasonsSince(ReasonMask reasons, Generation& lastObserved, Dispatch&& dispatch) const
  {
    Generation before;
    Generation through;
    {
      std::lock_guard lock(m_mutex);
      if (m_closed)
        return false;
      Generation latest{};
      for (std::size_t index = 0; index < REASON_COUNT; ++index)
      {
        if (reasons & ReasonBit(static_cast<ApplicationWakeReason>(index)))
          latest = std::max(latest, m_reasonGenerations[index]);
      }
      if (latest <= lastObserved)
        return false;
      before = lastObserved;
      through = lastObserved = latest;
    }
    TraceDispatch(before, through, reasons, dispatch);
    return true;
  }

  void Notify(ApplicationWakeReason reason = ApplicationWakeReason::UNSPECIFIED,
              std::uint64_t relatedIdentity = 0, std::uint64_t dependencyTrace = 0)
  {
    const bool recorderEnabled = KODI::UTILS::FlightRecorderIsEnabled();
    Generation before;
    Generation after;
    {
      std::lock_guard lock(m_mutex);
      if (m_closed)
        return;
      before = m_generation;
      ++m_generation;
      after = m_generation;
      const auto reasonIndex = ReasonIndex(reason);
      if (recorderEnabled)
      {
        m_reasonRelatedIdentities[reasonIndex] = relatedIdentity;
        m_reasonDependencyTraces[reasonIndex] = dependencyTrace;
      }
      if (reason == ApplicationWakeReason::FRAME_CALLBACK)
      {
        m_previousFrameCallbackGeneration = m_reasonGenerations[ReasonIndex(reason)];
        m_frameCallbackNotificationIdentity = relatedIdentity;
      }
      if (reason == ApplicationWakeReason::PRESENTATION_FEEDBACK)
      {
        m_previousFeedbackGeneration = m_reasonGenerations[ReasonIndex(reason)];
        m_feedbackNotificationIdentity = relatedIdentity;
      }
      if (reason == ApplicationWakeReason::GPU_COMPLETION)
      {
        m_previousExecutionGeneration = m_reasonGenerations[ReasonIndex(reason)];
        m_executionNotificationMarker = relatedIdentity;
      }
      if (reason == ApplicationWakeReason::VIDEO_ADMISSION)
        m_previousVideoAdmissionGeneration = m_reasonGenerations[ReasonIndex(reason)];
      m_reasonGenerations[ReasonIndex(reason)] = after;
    }
    const auto issuedNs = recorderEnabled ? KODI::UTILS::FlightRecorderMonotonicNowNs() : 0;
    m_changed.notify_all();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(reason),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::OWNER_WAKE_NOTIFICATION),
        {before, after, relatedIdentity, issuedNs, DiagnosticInstanceIdentity(),
         KODI::UTILS::CurrentFlightApplicationIteration(), dependencyTrace});
  }

  // A closed application port must never strand an indefinite future waiter.
  void Close()
  {
    Generation before;
    Generation after;
    {
      std::lock_guard lock(m_mutex);
      if (m_closed)
        return;
      m_closed = true;
      before = m_generation;
      ++m_generation;
      after = m_generation;
      m_reasonGenerations[ReasonIndex(ApplicationWakeReason::CLOSE)] = after;
    }
    const auto issuedNs = KODI::UTILS::FlightRecorderIsEnabled()
                              ? KODI::UTILS::FlightRecorderMonotonicNowNs()
                              : 0;
    m_changed.notify_all();
    KODI::UTILS::RecordFlightEvent(
        KODI::UTILS::FlightComponent::GUI_APPLICATION, KODI::UTILS::FlightEvent::STATE,
        static_cast<uint16_t>(ApplicationWakeReason::CLOSE),
        static_cast<uint16_t>(KODI::UTILS::FlightGuiPathReason::OWNER_WAKE_NOTIFICATION),
        {before, after, 0, issuedNs, DiagnosticInstanceIdentity()});
  }

  bool IsClosed() const
  {
    std::lock_guard lock(m_mutex);
    return m_closed;
  }

  void WaitForChange(Generation observed)
  {
    std::unique_lock lock(m_mutex);
    m_changed.wait(lock, [&] { return m_closed || m_generation != observed; });
  }

  // A bounded wait primitive; its caller owns the deadline and wake policy.
  template<typename Rep, typename Period>
  bool WaitForChangeFor(Generation observed, std::chrono::duration<Rep, Period> limit)
  {
    return WaitForChangeForDetailed(observed, limit).notified;
  }

  // Returns the same predicate result as WaitForChangeFor and snapshots closure while still
  // holding the predicate mutex, so instrumentation can distinguish timeout from close without
  // a second lock or a race with a later Close().
  template<typename Rep, typename Period>
  WaitResult WaitForChangeForDetailed(Generation observed,
                                      std::chrono::duration<Rep, Period> limit)
  {
    std::unique_lock lock(m_mutex);
    const bool notified = m_changed.wait_for(lock, limit, [&] { return m_generation != observed; });
    return {notified, m_closed, m_generation};
  }

  // Only the owner of a qualified presentation-release obligation may use
  // this narrower predicate. The absolute bound cannot be renewed by a
  // replenishment, a spurious wake or contention while acquiring the mutex.
  WaitResult WaitForPresentationReleaseUntil(Generation observed,
                                             std::chrono::steady_clock::time_point deadline)
  {
    return WaitForReasonsUntil(observed,
                               ~ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT),
                               deadline);
  }

  // Register against the same mutex used to publish work. Unlike the legacy
  // global notification result, a closed port is terminal even for a fresh snapshot.
  WaitResult WaitForReasonsUntil(Generation observed,
                                 ReasonMask reasons,
                                 std::chrono::steady_clock::time_point deadline)
  {
    std::unique_lock lock(m_mutex);
    const bool notified = m_changed.wait_until(lock, deadline, [&] {
      return m_closed || LatestGenerationLocked(reasons) > observed;
    });
    return {notified, m_closed, m_generation};
  }

  //! Hints already observed by their existing native media consumers. These are
  //! not completion receipts: pending GPU/resource dependencies retain their
  //! own notifications and deadlines. Replenishment has three consumers and
  //! can only be reconciled through the oldest of their observed generations.
  struct NativeMediaWaitHints
  {
    Generation retirement{};
    Generation replenishment{};
    // Still GUI work: only a qualified bounded selection wait may share its
    // execution. Do not advance the GUI generation or acknowledge this reason.
    bool deferPlayerCacheLevel{false};
    // Exact feedback already consumed by the owner. Never a fresh global snapshot.
    Generation feedback{};
    // An exact execution reason already consumed on the owner.
    Generation execution{};
    // VIDEO_ADMISSION has configuration, retirement and preparation consumers.
    // Only their oldest actually serviced generation may share the original wait.
    Generation admission{};
    // Exact callback already settled on the owner. It is not a backend
    // feedback certificate and cannot hide a second callback.
    uint64_t servicedCallbackIdentity{};

    void ReconcileVideoAdmission(Generation configuration, Generation retirement,
                                 Generation preparation) noexcept
    {
      admission = std::min({configuration, retirement, preparation});
    }

    static constexpr NativeMediaWaitHints FromServicedGenerations(
        Generation retirement, Generation replenishmentAdmission, Generation preparation,
        bool deferPlayerCacheLevel = false,
        Generation configuration = 0, Generation servicedExecution = 0) noexcept
    {
      return {retirement, std::min({retirement, replenishmentAdmission, preparation}),
              deferPlayerCacheLevel, 0, servicedExecution,
              std::min({configuration, retirement, preparation})};
    }
  };

  // Retain the original pass boundary for every other reason. Do not take a
  // fresh global snapshot: that could hide concurrent input, feedback or GPU
  // completion. A later media hint remains visible under the same mutex used
  // by Notify. Queue-tail deferral retains its existing qualified semantics.
  WaitResult WaitForNativeMediaUntil(Generation observed,
                                     std::chrono::steady_clock::time_point deadline,
                                     bool deferQueueTail,
                                     NativeMediaWaitHints reconciled,
                                     uint64_t deferredFrameCallbackIdentity = 0)
  {
    std::unique_lock lock(m_mutex);
    const bool notified = m_changed.wait_until(lock, deadline, [&] {
      return HasNativeMediaWorkLocked(observed, deferQueueTail, reconciled,
                                      deferredFrameCallbackIdentity);
    });
    return {notified, m_closed, m_generation};
  }

  //! A first wait must return normally for the callback. Only an exact sole
  //! actionable callback may justify an owner-local completion probe. This
  //! does not suppress or acknowledge any notification, and the second wait
  //! must reuse the original generation and deadline to catch racing work.
  [[nodiscard]] bool CanContinueNativeMediaWaitAfterCallback(
      Generation observed, bool deferQueueTail, NativeMediaWaitHints reconciled,
      uint64_t callbackIdentity) const
  {
    std::lock_guard lock(m_mutex);
    return IsSingleNewFrameCallbackLocked(observed, callbackIdentity) &&
           !HasNativeMediaWorkLocked(observed, deferQueueTail, reconciled, callbackIdentity);
  }

  //! Classify the exact feedback returned by the earlier wait without acknowledging it.
  //! A carried callback must have qualified its completion probe. Independent feedback
  //! carries no callback and cannot defer queue-tail or cache notifications.
  [[nodiscard]] std::optional<Generation> ObserveNativeMediaFeedbackContinuation(
      Generation observed, Generation returned, bool deferQueueTail,
      NativeMediaWaitHints reconciled, uint64_t callbackIdentity, uint64_t feedbackIdentity) const
  {
    std::lock_guard lock(m_mutex);
    const auto feedback = m_reasonGenerations[ReasonIndex(ApplicationWakeReason::PRESENTATION_FEEDBACK)];
    if (!feedbackIdentity || m_feedbackNotificationIdentity != feedbackIdentity ||
        feedback <= observed || feedback > returned || m_previousFeedbackGeneration > observed ||
        (callbackIdentity ? !IsSingleNewFrameCallbackLocked(observed, callbackIdentity)
                          : deferQueueTail || reconciled.deferPlayerCacheLevel))
      return std::nullopt;
    reconciled.feedback = feedback;
    return HasNativeMediaWorkLocked(observed, deferQueueTail, reconciled, callbackIdentity)
               ? std::nullopt : std::optional{feedback};
  }

  struct NativeMediaExecutionContinuation
  {
    Generation generation{};
    uint64_t marker{};
    bool operator==(const NativeMediaExecutionContinuation&) const noexcept = default;
  };

  //! Only one exact new execution hint, with no competing actionable work.
  //! This is a probe, not an acknowledgement or evidence of GPU completion.
  [[nodiscard]] std::optional<NativeMediaExecutionContinuation>
  ObserveNativeMediaExecutionContinuation(Generation observed, Generation returned,
                                          bool deferQueueTail,
                                          NativeMediaWaitHints reconciled) const
  {
    std::lock_guard lock(m_mutex);
    const auto execution = m_reasonGenerations[ReasonIndex(ApplicationWakeReason::GPU_COMPLETION)];
    if (!m_executionNotificationMarker || execution <= observed || execution > returned ||
        m_previousExecutionGeneration > observed)
      return std::nullopt;
    reconciled.execution = execution;
    return HasNativeMediaWorkLocked(observed, deferQueueTail, reconciled, 0)
               ? std::nullopt
               : std::optional{NativeMediaExecutionContinuation{execution, m_executionNotificationMarker}};
  }

  //! A single exact admission wake may be serviced on the owner before resuming
  //! an existing release wait. The probe never acknowledges any notification.
  [[nodiscard]] std::optional<Generation> ObserveNativeMediaVideoAdmissionContinuation(
      Generation observed, Generation returned, NativeMediaWaitHints reconciled) const
  {
    std::lock_guard lock(m_mutex);
    const auto admission = m_reasonGenerations[ReasonIndex(ApplicationWakeReason::VIDEO_ADMISSION)];
    if (admission <= observed || admission != returned || returned != m_generation ||
        m_previousVideoAdmissionGeneration > observed)
      return std::nullopt;
    reconciled.admission = admission;
    return HasNativeMediaWorkLocked(observed, false, reconciled, 0)
               ? std::nullopt : std::optional{admission};
  }

private:
  bool IsSingleNewFrameCallbackLocked(Generation observed, uint64_t identity) const noexcept
  {
    return identity != 0 && m_frameCallbackNotificationIdentity == identity &&
           m_reasonGenerations[ReasonIndex(ApplicationWakeReason::FRAME_CALLBACK)] > observed &&
           m_previousFrameCallbackGeneration <= observed;
  }

  bool HasNativeMediaWorkLocked(Generation observed, bool deferQueueTail,
                                NativeMediaWaitHints reconciled,
                                uint64_t deferredFrameCallbackIdentity) const noexcept
  {
    constexpr auto retirement = ReasonBit(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT);
    constexpr auto replenishment = ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT);
    constexpr auto callback = ReasonBit(ApplicationWakeReason::FRAME_CALLBACK);
    // A foreign or second callback and all independent work remain actionable.
    const auto callbackIdentity = deferredFrameCallbackIdentity ? deferredFrameCallbackIdentity
                                                                 : reconciled.servicedCallbackIdentity;
    const bool deferCallback = IsSingleNewFrameCallbackLocked(observed, callbackIdentity);
    constexpr auto feedback = ReasonBit(ApplicationWakeReason::PRESENTATION_FEEDBACK);
    constexpr auto execution = ReasonBit(ApplicationWakeReason::GPU_COMPLETION);
    constexpr auto admission = ReasonBit(ApplicationWakeReason::VIDEO_ADMISSION);
    const auto excluded = retirement | replenishment | feedback | execution | admission |
        (deferCallback ? callback : 0) |
        (reconciled.deferPlayerCacheLevel ? ReasonBit(ApplicationWakeReason::PLAYER_CACHE_LEVEL)
                                         : 0);
    return m_closed || LatestGenerationLocked(~excluded) > observed ||
           m_reasonGenerations[ReasonIndex(ApplicationWakeReason::VIDEO_ADMISSION)] >
               std::max(observed, reconciled.admission) ||
           m_reasonGenerations[ReasonIndex(ApplicationWakeReason::GPU_COMPLETION)] >
               std::max(observed, reconciled.execution) ||
           m_reasonGenerations[ReasonIndex(ApplicationWakeReason::PRESENTATION_FEEDBACK)] >
               std::max(observed, reconciled.feedback) ||
           m_reasonGenerations[ReasonIndex(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT)] >
               std::max(observed, reconciled.retirement) ||
           (!deferQueueTail &&
            m_reasonGenerations[ReasonIndex(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT)] >
                std::max(observed, reconciled.replenishment));
  }

  template<typename Dispatch>
  void TraceDispatch(Generation before, Generation through, ReasonMask reasons, Dispatch& dispatch) const
  {
    if (!KODI::UTILS::CAUSAL::ApplicationLatencyEnabled())
    {
      dispatch();
      return;
    }
    const std::array<uint64_t, 12> facts{
        KODI::UTILS::CurrentFlightApplicationIteration(), DiagnosticInstanceIdentity(),
        before, through, reasons, KODI::UTILS::NextFlightDiagnosticIdentity()};
    KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::DISPATCH, KODI::UTILS::FlightEvent::ADMIT, 0, facts);
    dispatch();
    KODI::UTILS::CAUSAL::Record(KODI::UTILS::CAUSAL::DISPATCH, KODI::UTILS::FlightEvent::COMPLETE, 0, facts);
  }

  static constexpr std::size_t REASON_COUNT =
      static_cast<std::size_t>(ApplicationWakeReason::COUNT);
  static_assert(REASON_COUNT <= sizeof(ReasonMask) * 8);

  static constexpr std::size_t ReasonIndex(ApplicationWakeReason reason) noexcept
  {
    const auto index = static_cast<std::size_t>(reason);
    return index < REASON_COUNT ? index : 0;
  }

  static constexpr ReasonMask GuiWorkReasons() noexcept
  {
    return ~(ReasonBit(ApplicationWakeReason::FRAME_CALLBACK) |
             ReasonBit(ApplicationWakeReason::PRESENTATION_FEEDBACK) |
             ReasonBit(ApplicationWakeReason::VIDEO_ADMISSION) |
             ReasonBit(ApplicationWakeReason::VIDEO_QUEUE_REPLENISHMENT) |
             ReasonBit(ApplicationWakeReason::GPU_COMPLETION) |
             ReasonBit(ApplicationWakeReason::RENDER_MANAGER_MAINTENANCE) |
             ReasonBit(ApplicationWakeReason::RENDER_MANAGER_RETIREMENT) |
             ReasonBit(ApplicationWakeReason::OUTPUT_AUTHORITY_MAILBOX));
  }

  Generation LatestGenerationLocked(ReasonMask reasons) const noexcept
  {
    reasons |= ReasonBit(ApplicationWakeReason::UNSPECIFIED) |
               ReasonBit(ApplicationWakeReason::CLOSE);
    Generation latest{};
    for (std::size_t index = 0; index < m_reasonGenerations.size(); ++index)
    {
      if (reasons & (ReasonMask{1} << index))
        latest = std::max(latest, m_reasonGenerations[index]);
    }
    return latest;
  }

  inline static std::atomic<std::uint64_t> s_nextDiagnosticInstanceIdentity{1};
  const std::uint64_t m_diagnosticInstanceIdentity{
      s_nextDiagnosticInstanceIdentity.fetch_add(1, std::memory_order_relaxed)};
  mutable std::mutex m_mutex;
  std::condition_variable m_changed;
  Generation m_generation{0};
  // Latest global sequence per reason, not a consumed event or another owner.
  std::array<Generation, REASON_COUNT> m_reasonGenerations{};
  std::array<uint64_t, REASON_COUNT> m_reasonRelatedIdentities{};
  std::array<uint64_t, REASON_COUNT> m_reasonDependencyTraces{};
  Generation m_previousFrameCallbackGeneration{};
  uint64_t m_frameCallbackNotificationIdentity{};
  Generation m_previousFeedbackGeneration{};
  uint64_t m_feedbackNotificationIdentity{};
  Generation m_previousExecutionGeneration{};
  Generation m_previousVideoAdmissionGeneration{};
  uint64_t m_executionNotificationMarker{};
  bool m_closed{false};
};
