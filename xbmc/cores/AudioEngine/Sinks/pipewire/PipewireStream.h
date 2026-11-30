/*
 *  Copyright (C) 2010-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class CEvent;

#include <pipewire/core.h>
#include <pipewire/loop.h>
#include <pipewire/properties.h>
#include <pipewire/stream.h>

namespace KODI
{
namespace PIPEWIRE
{

class CPipewireCore;

struct PipewireStreamPolicy
{
  bool passthrough{false};
  std::string targetObject;
};

enum class PipewireTargetObjectSource
{
  NONE,
  NODE_NAME,
  OBJECT_SERIAL,
};

// A PipeWire registry id, object.id, object.serial, and node.name are
// transient child-incarnation facts, not endpoint identity. target.object
// accepts a node name or object serial; prefer the current node name because
// it is a valid current target token. In-process endpoint replacement is
// resolved separately from the parent Audio/Device incarnation and
// api.alsa.path.
struct PipewireTarget
{
  uint32_t registryNodeId{PW_ID_ANY};
  std::string nodeName;
  std::string objectId;
  std::string objectSerial;
  std::string deviceId;
  std::string targetObject;
  PipewireTargetObjectSource source{PipewireTargetObjectSource::NONE};
};

PipewireTarget MakePipewireTarget(uint32_t registryNodeId,
                                  std::string nodeName,
                                  std::string objectId,
                                  std::string objectSerial,
                                  std::string deviceId);
const char* PipewireTargetObjectSourceName(PipewireTargetObjectSource source);

// PipeWire requires the global connect target to remain unconstrained when
// target.object selects the endpoint. Direct global-id targeting is deprecated
// and races node replacement.
constexpr uint32_t GetPipewireConnectTargetId()
{
  return PW_ID_ANY;
}

pw_properties* CreatePipewireStreamProperties(const PipewireStreamPolicy& policy);
pw_stream_flags GetPipewireStreamFlags(bool passthrough);

//! Clear submission metadata only while the buffer is client-owned.
//! Return the first writable data plane, or nullptr for an unusable buffer.
spa_data* PreparePipewireOutputBuffer(pw_buffer& buffer);

//! One-way actor retry hint.
//!
//! The RT SPSC process callback never calls Kodi CEvent directly. Capacity is
//! signalled through PipeWire's loop event and reaches this ordinary-thread
//! handoff without producer acknowledgement.
void PublishTransportCapacity(CEvent* wakeup);

bool IsPipewireStreamTerminal(bool reachedStreaming, pw_stream_state state);

struct PipewireStreamStateAction
{
  bool terminal{false};
  bool wakeTransport{false};
};

PipewireStreamStateAction GetPipewireStreamStateAction(bool reachedStreaming,
                                                       pw_stream_state state);

// A6.5_RT_PIPEWIRE_TRANSPORT
//
// Single-producer/single-consumer prepared-frame queue.
//
// The producer is the ActiveAESink actor through
// CAESinkPipewire::TryAddPackets(). The consumer is PipeWire's RT process
// callback. Storage is allocated during sink initialization; neither Write()
// nor ReadExact() allocates or blocks.
struct PipewireTransportRange
{
  unsigned int frames{0};

  // Discard epoch under which this range was prepared/consumed.
  uint64_t epoch{0};

  // Absolute SPSC frame positions. endFrame is exclusive.
  uint64_t beginFrame{0};
  uint64_t endFrame{0};

  bool IsValid() const
  {
    return frames > 0 &&
           endFrame > beginFrame &&
           endFrame - beginFrame == frames;
  }
};

struct PipewirePhysicalCursor
{
  // Epoch of the most recently queued physical range.
  uint64_t epoch{0};

  // Absolute exclusive end of the most recently queued physical range.
  uint64_t submittedThroughFrame{0};
};

// A6.5_RT02B_PHYSICAL_RECEIPT
//
// Single-producer/single-consumer prepared-frame queue.
//
// There are now deliberately two different facts:
//
//   WriteTracked()
//       = bytes became PREPARED sink-owned inventory
//
//   PublishPhysicalSubmission()
//       = ReadExactTracked() bytes were actually queued to PipeWire
//
// These facts must never be collapsed again.
class PipewireSpscTransport
{
public:
  void Configure(uint32_t frameSize, uint32_t capacityFrames);

  bool IsConfigured() const
  {
    return m_frameSize != 0 &&
           m_capacityFrames != 0 &&
           !m_storage.empty();
  }

  uint32_t FrameSize() const { return m_frameSize; }
  uint32_t CapacityFrames() const { return m_capacityFrames; }

  PipewireTransportRange WriteTracked(const uint8_t* data,
                                      unsigned int frames);

  // Compatibility wrapper while RT-02B2 moves the sink interface from
  // "accepted" to explicit PREPARED semantics.
  unsigned int Write(const uint8_t* data, unsigned int frames)
  {
    return WriteTracked(data, frames).frames;
  }

  // Consume only a complete PipeWire request. Returning an invalid/zero range
  // leaves queued prepared data untouched.
  PipewireTransportRange ReadExactTracked(uint8_t* data,
                                          unsigned int frames);

  // PCM may consume a shorter contiguous prepared range.
  PipewireTransportRange ReadUpToTracked(uint8_t* data, unsigned int frames);

  // Compatibility wrapper for deterministic tests and any remaining caller.
  unsigned int ReadExact(uint8_t* data, unsigned int frames)
  {
    return ReadExactTracked(data, frames).frames;
  }

  // Called only after pw_stream_queue_buffer() succeeds.
  //
  // This is the physical receipt publication boundary.
  void PublishPhysicalSubmission(const PipewireTransportRange& range);

  PipewirePhysicalCursor GetPhysicalCursor() const;

  uint64_t CurrentEpoch() const
  {
    return m_epoch.load(std::memory_order_acquire);
  }

  // Producer-side revocation. Storage is not reused until the consumer has
  // acknowledged the discard barrier by advancing m_readFrames.
  //
  // New prepared work receives a new epoch.
  void Discard();

  uint64_t QueuedFrames() const;

private:
  PipewireTransportRange ReadTracked(uint8_t* data, unsigned int frames, bool exact);
  std::vector<uint8_t> m_storage;

  uint32_t m_frameSize{0};
  uint32_t m_capacityFrames{0};

  // Monotonic absolute frame positions.
  //
  // Exactly one producer writes m_writeFrames.
  // Exactly one RT consumer writes m_readFrames.
  std::atomic<uint64_t> m_writeFrames{0};
  std::atomic<uint64_t> m_readFrames{0};

  // Highest producer write position revoked by reset/discard.
  std::atomic<uint64_t> m_discardThroughFrames{0};

  // Changes only at explicit discard boundaries.
  std::atomic<uint64_t> m_epoch{1};

  // Single RT writer / non-RT readers.
  //
  // Version is a tiny seqlock so epoch/end are read as one coherent receipt.
  std::atomic<uint64_t> m_physicalCursorVersion{0};
  std::atomic<uint64_t> m_physicalEpoch{0};
  std::atomic<uint64_t> m_physicalSubmittedThroughFrame{0};
};

// A timing sample must not span an RT submission or predate the last flush.
// A physical cursor remains a valid receipt independently of timing validity.
constexpr bool IsPipewireTimingSnapshotCurrent(uint64_t before,
                                               uint64_t after,
                                               int64_t snapshotNsec,
                                               uint64_t notBeforeNsec)
{
  return !(before & 1U) && before == after && snapshotNsec > 0 &&
         static_cast<uint64_t>(snapshotNsec) > notBeforeNsec;
}

struct PipewireRealtimeStats
{
  uint64_t processCallbacks{0};
  uint64_t submittedFrames{0};
  uint64_t underruns{0};
};

class CPipewireStream
{
public:
  CPipewireStream(CPipewireCore& core, const PipewireStreamPolicy& policy);
  CPipewireStream() = delete;
  ~CPipewireStream();

  pw_stream* Get() const { return m_stream.get(); }

  CPipewireCore& GetCore() const { return m_core; }

  bool Connect(uint32_t id,
               const pw_direction& direction,
               std::vector<const spa_pod*>& params,
               const pw_stream_flags& flags);

  pw_stream_state GetState() const;
  bool HasTerminalError() const
  {
    return m_terminalError.load(std::memory_order_acquire);
  }
  bool SetActive(bool active);

  pw_buffer* GetBuffer();
  pw_buffer* PeekBuffer();
  void QueueBuffer();

  void Flush(bool drain);

  // A6_PHYSICAL_DISCARD
  // Non-draining queue/converter purge. Caller owns thread-loop locking.
  int DiscardQueued();

  uint32_t GetNodeId();

  void UpdateProperties(spa_dict* dict);

  // A6_PIPEWIRE_TIMING_VALIDITY
  //
  // Return PipeWire's timing-query status explicitly. The output snapshot
  // is zero-initialized and is authoritative only when the return value is
  // non-negative.
  int GetTime(pw_time& time,
              PipewirePhysicalCursor* cursor = nullptr,
              uint64_t* preparedFrames = nullptr) const;

  // A6_DELAY_STATUS_VALIDITY
  // PipeWire clock directly comparable with pw_time::now.
  uint64_t GetNsec() const;

  bool NeedsData() const;
  bool IsWritable() const;

  void SetTransportWakeup(CEvent* wakeup)
  {
    m_transportWakeup.store(
        wakeup,
        std::memory_order_release);
  }

  static bool IsWritableState(bool running,
                              pw_stream_state state,
                              bool needsData);

  void ConfigureRealtimeTransport(uint32_t frameSize,
                                  uint32_t capacityFrames)
  {
    m_realtimeTransport.Configure(
        frameSize,
        capacityFrames);

    m_rtProcessCallbacks.store(
        0,
        std::memory_order_relaxed);

    m_rtSubmittedFrames.store(
        0,
        std::memory_order_relaxed);

    m_rtUnderruns.store(
        0,
        std::memory_order_relaxed);
  }

  bool HasRealtimeTransport() const
  {
    return m_realtimeTransport.IsConfigured();
  }

  PipewireTransportRange WriteRealtimeTransportTracked(
      const uint8_t* data,
      unsigned int frames)
  {
    return m_realtimeTransport.WriteTracked(
        data,
        frames);
  }

  unsigned int WriteRealtimeTransport(const uint8_t* data,
                                      unsigned int frames)
  {
    return WriteRealtimeTransportTracked(
        data,
        frames).frames;
  }

  PipewirePhysicalCursor GetRealtimePhysicalCursor() const
  {
    return m_realtimeTransport.GetPhysicalCursor();
  }

  uint64_t GetRealtimeTransportEpoch() const
  {
    return m_realtimeTransport.CurrentEpoch();
  }

  uint64_t GetRealtimeQueuedFrames() const
  {
    return m_realtimeTransport.QueuedFrames();
  }

  void DiscardRealtimeTransport()
  {
    m_realtimeTransport.Discard();
  }

  PipewireRealtimeStats GetRealtimeStats() const
  {
    return {
        m_rtProcessCallbacks.load(
            std::memory_order_acquire),

        m_rtSubmittedFrames.load(
            std::memory_order_acquire),

        m_rtUnderruns.load(
            std::memory_order_acquire),
    };
  }

private:
  // A6.5_RT02A_CAPACITY_EVENT
  //
  // Process() signals a PipeWire loop event from the RT graph thread.
  // This callback runs on the ordinary PipeWire thread loop and is the only
  // place where the Kodi CEvent wake is performed.
  static void CapacityEvent(void* userdata, uint64_t count);

  static void StateChanged(void* userdata,
                           enum pw_stream_state old,
                           enum pw_stream_state state,
                           const char* error);
  static void IoChanged(void* userdata, uint32_t id, void* area, uint32_t size);
  static void ParamChanged(void* userdata, uint32_t id, const spa_pod* param);
  static void AddBuffer(void* userdata, pw_buffer* buffer);
  static void RemoveBuffer(void* userdata, pw_buffer* buffer);
  static void Process(void* userdata);
  static void Drained(void* userdata);
  void Stop();

  static pw_stream_events CreateStreamEvents();

  CPipewireCore& m_core;
  const bool m_passthrough;

  const pw_stream_events m_streamEvents;

  spa_hook m_streamListener;

  pw_buffer* m_buffer;

  // PCM keeps the existing actor-owned capacity path. Encoded
  // passthrough instead uses m_realtimeTransport and lets Process() consume
  // already-prepared frames at PipeWire graph cadence.
  std::atomic_bool m_needsData{false};
  std::atomic_bool m_running{false};
  std::atomic_bool m_discarding{false};
  // Main-loop owner only: invalidate graph timing across activation and flush.
  uint64_t m_timingNotBeforeNsec{0};
  // Sole RT writer. An odd version covers dequeue through physical receipt.
  std::atomic<uint64_t> m_rtSubmissionVersion{0};
  std::atomic_bool m_terminalError{false};
  std::atomic_bool m_reachedStreaming{false};

  std::atomic<CEvent*> m_transportWakeup{nullptr};

  // A6.5_RT02A_CAPACITY_EVENT
  //
  // pw_loop_signal_event() is the RT -> non-RT bridge. The RT callback never
  // calls CEvent::Set() directly.
  pw_loop* m_capacityLoop{nullptr};
  spa_source* m_capacityEvent{nullptr};

  PipewireSpscTransport m_realtimeTransport;

  std::atomic<uint64_t> m_rtProcessCallbacks{0};
  std::atomic<uint64_t> m_rtSubmittedFrames{0};
  std::atomic<uint64_t> m_rtUnderruns{0};

  struct PipewireStreamDeleter
  {
    void operator()(pw_stream* p) { pw_stream_destroy(p); }
  };

  std::unique_ptr<pw_stream, PipewireStreamDeleter> m_stream;
};

} // namespace PIPEWIRE
} // namespace KODI
