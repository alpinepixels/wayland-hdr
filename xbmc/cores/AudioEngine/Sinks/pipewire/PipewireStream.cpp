/*
 *  Copyright (C) 2010-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PipewireStream.h"

#include "PipewireContext.h"
#include "PipewireCore.h"
#include "PipewireThreadLoop.h"
#include "threads/Event.h"
#include "utils/log.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <stdexcept>

#include <pipewire/keys.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>

using namespace KODI;
using namespace PIPEWIRE;

PipewireTarget PIPEWIRE::MakePipewireTarget(uint32_t registryNodeId,
                                             std::string nodeName,
                                             std::string objectId,
                                             std::string objectSerial,
                                             std::string deviceId)
{
  PipewireTarget target;
  target.registryNodeId = registryNodeId;
  target.nodeName = std::move(nodeName);
  target.objectId = std::move(objectId);
  target.objectSerial = std::move(objectSerial);
  target.deviceId = std::move(deviceId);

  // PW_KEY_TARGET_OBJECT permits node.name or object.serial. These are current
  // incarnation target tokens only; in-process endpoint identity is resolved
  // by the sink from parent device.id/api.alsa.path. Serial remains a
  // compatibility fallback for nameless nodes.
  if (!target.nodeName.empty())
  {
    target.targetObject = target.nodeName;
    target.source = PipewireTargetObjectSource::NODE_NAME;
  }
  else if (!target.objectSerial.empty())
  {
    target.targetObject = target.objectSerial;
    target.source = PipewireTargetObjectSource::OBJECT_SERIAL;
  }

  return target;
}

const char* PIPEWIRE::PipewireTargetObjectSourceName(PipewireTargetObjectSource source)
{
  switch (source)
  {
    case PipewireTargetObjectSource::NODE_NAME:
      return "node.name";
    case PipewireTargetObjectSource::OBJECT_SERIAL:
      return "object.serial";
    case PipewireTargetObjectSource::NONE:
      return "none";
  }

  return "unknown";
}

pw_properties* PIPEWIRE::CreatePipewireStreamProperties(const PipewireStreamPolicy& policy)
{
  pw_properties* properties = pw_properties_new(nullptr, nullptr);
  if (!policy.targetObject.empty())
    pw_properties_set(properties, PW_KEY_TARGET_OBJECT, policy.targetObject.c_str());
  if (policy.passthrough)
  {
    pw_properties_set(properties, PW_KEY_NODE_EXCLUSIVE, "true");
    pw_properties_set(properties, PW_KEY_STREAM_DONT_REMIX, "true");
  }
  return properties;
}

pw_stream_flags PIPEWIRE::GetPipewireStreamFlags(bool passthrough)
{
  // A6.6_02_PCM_RT_TRANSPORT
  //
  // RT_PROCESS describes how the process callback consumes carrier frames.
  // It is independent of whether those frames are PCM or IEC61937.
  //
  // Every CAESinkPipewire stream now owns the preallocated SPSC transport,
  // so both PCM and passthrough use the same graph-cadence callback contract.
  //
  // Passthrough policy remains orthogonal: only passthrough requests
  // EXCLUSIVE here and DONT_REMIX in CreatePipewireStreamProperties().
  int flags =
      PW_STREAM_FLAG_AUTOCONNECT |
      PW_STREAM_FLAG_INACTIVE |
      PW_STREAM_FLAG_MAP_BUFFERS |
      PW_STREAM_FLAG_RT_PROCESS;

  if (passthrough)
    flags |= PW_STREAM_FLAG_EXCLUSIVE;

  // Never set PW_STREAM_FLAG_ASYNC explicitly.
  //
  // EARLY_PROCESS belonged to the retired actor-side PCM transport path and
  // must not compete with the realtime SPSC callback contract.
  return static_cast<pw_stream_flags>(flags);
}

spa_data* PIPEWIRE::PreparePipewireOutputBuffer(pw_buffer& buffer)
{
  // The previous size belongs to the previous queue cycle. Only change it
  // after dequeue, never while PipeWire owns the buffer.
  buffer.size = 0;
  if (!buffer.buffer || !buffer.buffer->datas || buffer.buffer->n_datas == 0)
    return nullptr;

  for (uint32_t i = 0; i < buffer.buffer->n_datas; ++i)
  {
    if (auto* chunk = buffer.buffer->datas[i].chunk)
    {
      chunk->offset = 0;
      chunk->stride = 0;
      chunk->size = 0;
    }
  }

  auto& data = buffer.buffer->datas[0];
  return data.data && data.chunk ? &data : nullptr;
}

void PIPEWIRE::PublishTransportCapacity(CEvent* wakeup)
{
  if (wakeup)
    wakeup->Set();
}

bool PIPEWIRE::IsPipewireStreamTerminal(bool reachedStreaming, pw_stream_state state)
{
  return state == PW_STREAM_STATE_ERROR ||
         (reachedStreaming && state == PW_STREAM_STATE_UNCONNECTED);
}

PIPEWIRE::PipewireStreamStateAction PIPEWIRE::GetPipewireStreamStateAction(
    bool reachedStreaming, pw_stream_state state)
{
  const bool terminal = IsPipewireStreamTerminal(reachedStreaming, state);
  return {terminal, terminal && reachedStreaming};
}

void PipewireSpscTransport::Configure(uint32_t frameSize,
                                      uint32_t capacityFrames)
{
  m_frameSize = frameSize;
  m_capacityFrames = capacityFrames;

  m_storage.assign(
      static_cast<size_t>(frameSize) *
          capacityFrames,
      0);

  m_writeFrames.store(
      0,
      std::memory_order_relaxed);

  m_readFrames.store(
      0,
      std::memory_order_relaxed);

  m_discardThroughFrames.store(
      0,
      std::memory_order_relaxed);

  m_epoch.store(
      1,
      std::memory_order_relaxed);

  m_physicalCursorVersion.store(
      0,
      std::memory_order_relaxed);

  m_physicalEpoch.store(
      0,
      std::memory_order_relaxed);

  m_physicalSubmittedThroughFrame.store(
      0,
      std::memory_order_relaxed);
}

PipewireTransportRange PipewireSpscTransport::WriteTracked(
    const uint8_t* data,
    unsigned int frames)
{
  PipewireTransportRange result;

  if (!IsConfigured() ||
      !data ||
      frames == 0)
  {
    return result;
  }

  const uint64_t write =
      m_writeFrames.load(
          std::memory_order_relaxed);

  const uint64_t read =
      m_readFrames.load(
          std::memory_order_acquire);

  const uint64_t used =
      write - read;

  if (used >= m_capacityFrames)
    return result;

  const unsigned int writable =
      std::min<uint64_t>(
          frames,
          static_cast<uint64_t>(
              m_capacityFrames) -
              used);

  const uint32_t startFrame =
      static_cast<uint32_t>(
          write %
          m_capacityFrames);

  const unsigned int firstFrames =
      std::min<unsigned int>(
          writable,
          m_capacityFrames -
              startFrame);

  std::memcpy(
      m_storage.data() +
          static_cast<size_t>(
              startFrame) *
              m_frameSize,
      data,
      static_cast<size_t>(
          firstFrames) *
          m_frameSize);

  const unsigned int secondFrames =
      writable -
      firstFrames;

  if (secondFrames)
  {
    std::memcpy(
        m_storage.data(),
        data +
            static_cast<size_t>(
                firstFrames) *
                m_frameSize,
        static_cast<size_t>(
            secondFrames) *
            m_frameSize);
  }

  const uint64_t endFrame =
      write + writable;

  m_writeFrames.store(
      endFrame,
      std::memory_order_release);

  result.frames =
      writable;

  result.epoch =
      m_epoch.load(
          std::memory_order_acquire);

  result.beginFrame =
      write;

  result.endFrame =
      endFrame;

  return result;
}

PipewireTransportRange PipewireSpscTransport::ReadExactTracked(
    uint8_t* data,
    unsigned int frames)
{
  return ReadTracked(data, frames, true);
}

PipewireTransportRange PipewireSpscTransport::ReadUpToTracked(uint8_t* data, unsigned int frames)
{
  return ReadTracked(data, frames, false);
}

PipewireTransportRange PipewireSpscTransport::ReadTracked(uint8_t* data, unsigned int frames, bool exact)
{
  PipewireTransportRange result;

  if (!IsConfigured() ||
      !data ||
      frames == 0)
  {
    return result;
  }

  uint64_t read =
      m_readFrames.load(
          std::memory_order_relaxed);

  const uint64_t discard =
      m_discardThroughFrames.load(
          std::memory_order_acquire);

  if (read < discard)
  {
    read = discard;

    m_readFrames.store(
        read,
        std::memory_order_release);
  }

  const uint64_t epoch =
      m_epoch.load(
          std::memory_order_acquire);

  const uint64_t write =
      m_writeFrames.load(
          std::memory_order_acquire);

  if (write <= read || (exact && write - read < frames))
    return result;

  frames = static_cast<unsigned int>(std::min<uint64_t>(frames, write - read));

  const uint32_t startFrame =
      static_cast<uint32_t>(
          read %
          m_capacityFrames);

  const unsigned int firstFrames =
      std::min<unsigned int>(
          frames,
          m_capacityFrames -
              startFrame);

  std::memcpy(
      data,
      m_storage.data() +
          static_cast<size_t>(
              startFrame) *
              m_frameSize,
      static_cast<size_t>(
          firstFrames) *
              m_frameSize);

  const unsigned int secondFrames =
      frames -
      firstFrames;

  if (secondFrames)
  {
    std::memcpy(
        data +
            static_cast<size_t>(
                firstFrames) *
                m_frameSize,
        m_storage.data(),
        static_cast<size_t>(
            secondFrames) *
            m_frameSize);
  }

  // Reset may race the copy. In that case the copied bytes are never
  // published into PipeWire.
  const uint64_t discardAfterCopy =
      m_discardThroughFrames.load(
          std::memory_order_acquire);

  if (discardAfterCopy > read)
  {
    m_readFrames.store(
        discardAfterCopy,
        std::memory_order_release);

    return result;
  }

  const uint64_t endFrame =
      read + frames;

  m_readFrames.store(
      endFrame,
      std::memory_order_release);

  result.frames =
      frames;

  result.epoch =
      epoch;

  result.beginFrame =
      read;

  result.endFrame =
      endFrame;

  return result;
}

void PipewireSpscTransport::PublishPhysicalSubmission(
    const PipewireTransportRange& range)
{
  if (!range.IsValid())
    return;

  // A6.5_RT02B_PHYSICAL_RECEIPT
  //
  // Single RT writer. Versioned publication prevents a non-RT reader from
  // pairing a new epoch with an old absolute end (or vice versa).
  m_physicalCursorVersion.fetch_add(
      1,
      std::memory_order_acq_rel);

  m_physicalEpoch.store(
      range.epoch,
      std::memory_order_relaxed);

  m_physicalSubmittedThroughFrame.store(
      range.endFrame,
      std::memory_order_relaxed);

  m_physicalCursorVersion.fetch_add(
      1,
      std::memory_order_release);
}

PipewirePhysicalCursor PipewireSpscTransport::GetPhysicalCursor() const
{
  PipewirePhysicalCursor cursor;

  for (;;)
  {
    const uint64_t before =
        m_physicalCursorVersion.load(
            std::memory_order_acquire);

    if (before & 1U)
      continue;

    cursor.epoch =
        m_physicalEpoch.load(
            std::memory_order_relaxed);

    cursor.submittedThroughFrame =
        m_physicalSubmittedThroughFrame.load(
            std::memory_order_relaxed);

    const uint64_t after =
        m_physicalCursorVersion.load(
            std::memory_order_acquire);

    if (before == after)
      return cursor;
  }
}

void PipewireSpscTransport::Discard()
{
  const uint64_t write =
      m_writeFrames.load(
          std::memory_order_acquire);

  // First make the obsolete prepared prefix unreachable to the consumer.
  m_discardThroughFrames.store(
      write,
      std::memory_order_release);

  // New writes now belong to a new receipt epoch. Absolute frame positions
  // remain monotonic, so discarded gaps can never masquerade as physically
  // submitted frames in the new epoch.
  m_epoch.fetch_add(
      1,
      std::memory_order_acq_rel);
}

uint64_t PipewireSpscTransport::QueuedFrames() const
{
  const uint64_t write =
      m_writeFrames.load(
          std::memory_order_acquire);

  const uint64_t read =
      m_readFrames.load(
          std::memory_order_acquire);

  const uint64_t discard =
      m_discardThroughFrames.load(
          std::memory_order_acquire);

  const uint64_t effectiveRead =
      std::max(
          read,
          discard);

  return write >= effectiveRead
             ? write - effectiveRead
             : 0;
}

CPipewireStream::CPipewireStream(CPipewireCore& core, const PipewireStreamPolicy& policy)
  : m_core(core),
    m_passthrough(policy.passthrough),
    m_streamEvents(CreateStreamEvents()),
    m_buffer(nullptr)
{
  m_stream.reset(pw_stream_new(core.Get(), nullptr, CreatePipewireStreamProperties(policy)));
  if (!m_stream)
  {
    CLog::Log(LOGERROR, "CPipewireStream: failed to create stream: {}", strerror(errno));
    throw std::runtime_error("CPipewireStream: failed to create stream");
  }

  pw_stream_add_listener(m_stream.get(), &m_streamListener, &m_streamEvents, this);

  // A6.5_RT02A_CAPACITY_EVENT
  //
  // This is the same producer/refill topology used by PipeWire's
  // audio-src-ring example:
  //
  //   RT process()
  //       -> pw_loop_signal_event()
  //       -> ordinary PipeWire loop callback
  //       -> Kodi actor CEvent::Set()
  //
  // No Kodi mutex or condition variable is touched from the RT callback.
  m_capacityLoop =
      core.GetContext()
          .GetThreadLoop()
          .Get();

  m_capacityEvent =
      pw_loop_add_event(
          m_capacityLoop,
          CapacityEvent,
          this);

  if (!m_capacityEvent)
  {
    spa_hook_remove(&m_streamListener);

    throw std::runtime_error(
        "CPipewireStream: failed to create transport capacity event");
  }
}

void CPipewireStream::Stop()
{
  // Process() never waits for transport acknowledgement. Closing readiness
  // is consequently immediate and cannot wait behind sink capacity.
  m_running.store(
      false,
      std::memory_order_release);

  m_needsData.store(
      false,
      std::memory_order_release);
}

CPipewireStream::~CPipewireStream()
{
  Stop();

  if (m_capacityEvent && m_capacityLoop)
  {
    pw_loop_destroy_source(
        m_capacityLoop,
        m_capacityEvent);

    m_capacityEvent = nullptr;
  }

  spa_hook_remove(&m_streamListener);
}

bool CPipewireStream::Connect(uint32_t id,
                              const pw_direction& direction,
                              std::vector<const spa_pod*>& params,
                              const pw_stream_flags& flags)
{
  int ret = pw_stream_connect(m_stream.get(), direction, id, flags, params.data(), params.size());
  if (ret < 0)
  {
    CLog::Log(LOGERROR, "CPipewireStream: failed to connect stream: {}", spa_strerror(ret));
    return false;
  }

  return true;
}

pw_stream_state CPipewireStream::GetState() const
{
  return pw_stream_get_state(m_stream.get(), nullptr);
}

bool CPipewireStream::SetActive(bool active)
{
  if (!active)
    Stop();
  else
    m_timingNotBeforeNsec = GetNsec();

  // Publish running before activation so an immediately delivered process
  // callback cannot observe the previous lifecycle and lose the first request.
  m_running.store(
      active,
      std::memory_order_release);

  const int ret =
      pw_stream_set_active(
          m_stream.get(),
          active);

  if (ret < 0)
  {
    m_running.store(
        false,
        std::memory_order_release);

    return false;
  }

  return true;
}

pw_buffer* CPipewireStream::PeekBuffer()
{
  return m_buffer;
}

pw_buffer* CPipewireStream::GetBuffer()
{
  if (!m_buffer)
  {
    m_buffer = pw_stream_dequeue_buffer(m_stream.get());
    if (m_buffer && !PreparePipewireOutputBuffer(*m_buffer))
    {
      QueueBuffer();
      return nullptr;
    }
  }
  return m_buffer;
}

void CPipewireStream::QueueBuffer()
{
  if (!m_buffer)
    return;

  pw_stream_queue_buffer(m_stream.get(), m_buffer);
  m_buffer = nullptr;

  m_needsData.store(
      false,
      std::memory_order_release);
}

bool CPipewireStream::NeedsData() const
{
  return m_needsData.load(
      std::memory_order_acquire);
}

bool CPipewireStream::IsWritable() const
{
  return IsWritableState(
      m_running.load(
          std::memory_order_acquire),
      GetState(),
      NeedsData());
}

bool CPipewireStream::IsWritableState(bool running,
                                      pw_stream_state state,
                                      bool needsData)
{
  return running && state == PW_STREAM_STATE_STREAMING && needsData;
}

void CPipewireStream::Flush(bool drain)
{
  Stop();

  if (drain)
  {
    pw_stream_flush(m_stream.get(), true);
    return;
  }

  const int ret = DiscardQueued();
  if (ret < 0)
    CLog::Log(LOGERROR, "CPipewireStream: physical flush failed: {}", spa_strerror(ret));
}

// A6_PHYSICAL_DISCARD
//
// Unlike lifecycle Flush(), this is an in-playback transport discard.
// Do not Stop(), drain, or change m_running here.
int CPipewireStream::DiscardQueued()
{
  // Close admission first, then synchronize with the actual processing loop.
  // The ordinary PipeWire thread-loop lock does not settle an RT callback.
  // No new callback may dequeue a buffer until the physical purge completes.
  m_discarding.store(true, std::memory_order_release);
  m_timingNotBeforeNsec = GetNsec();

  auto fail = [this](int error)
  {
    // The physical queue is uncertain. Do not admit more media to this stream.
    m_terminalError.store(true, std::memory_order_release);
    Stop();
    PublishTransportCapacity(m_transportWakeup.load(std::memory_order_acquire));
    return error;
  };

  pw_loop* dataLoop = pw_stream_get_data_loop(m_stream.get());
  if (!dataLoop)
    return fail(-EIO);

  // Use PipeWire's blocking loop invocation, including its idle-loop path.
  // This barrier waits on the control thread only, not inside Process().
  const int barrier = pw_loop_invoke(
      dataLoop,
      [](spa_loop*, bool, uint32_t, const void*, size_t, void*) -> int { return 0; },
      0, nullptr, 0, true, nullptr);
  if (barrier != 0)
    return fail(barrier < 0 ? barrier : -EIO);

  // Every pre-discard callback has now settled its physical submission.
  // Revoke prepared inventory only after that boundary.
  m_realtimeTransport.Discard();

  // A partially filled dequeued buffer is backend-owned physical transport as
  // well.  Return it empty before flushing; otherwise an old generation could
  // be queued by a later retry after logical revocation.
  if (m_buffer)
  {
    PreparePipewireOutputBuffer(*m_buffer);
    QueueBuffer();
  }

  const int ret = pw_stream_flush(m_stream.get(), false);
  if (ret < 0)
    return fail(ret);

  // PipeWire 1.6 resets queue counters independently of its cached graph
  // position. Reject the old timing snapshot even if its arithmetic happens
  // to be representable. A subsequent graph observation must establish time.
  m_timingNotBeforeNsec = GetNsec();
  m_discarding.store(false, std::memory_order_release);
  return ret;
}

uint32_t CPipewireStream::GetNodeId()
{
  return pw_stream_get_node_id(m_stream.get());
}

void CPipewireStream::UpdateProperties(spa_dict* dict)
{
  pw_stream_update_properties(m_stream.get(), dict);
}

// A6_PIPEWIRE_TIMING_VALIDITY
int CPipewireStream::GetTime(pw_time& time,
                             PipewirePhysicalCursor* cursor,
                             uint64_t* preparedFrames) const
{
  time = {};
  // The main-loop owner serializes this query with lifecycle changes and the
  // producer. RT submission remains independent. Sample optimistically and
  // reject a collision rather than locking or waiting for the data loop.
  const uint64_t before = m_rtSubmissionVersion.load();
  if (cursor)
    *cursor = m_realtimeTransport.GetPhysicalCursor();

  if (m_discarding.load(std::memory_order_acquire) || (before & 1U))
    return -EAGAIN;

  const int ret = pw_stream_get_time_n(m_stream.get(), &time, sizeof(time));
  if (ret < 0)
    return ret;

  if (preparedFrames)
    *preparedFrames = m_realtimeTransport.QueuedFrames();

  // Keep the timing/inventory reads within the submission-version bracket.
  std::atomic_thread_fence(std::memory_order_seq_cst);
  const uint64_t after = m_rtSubmissionVersion.load();
  if (!IsPipewireTimingSnapshotCurrent(before, after, time.now, m_timingNotBeforeNsec) ||
      (cursor && cursor->epoch != m_realtimeTransport.CurrentEpoch()))
    return -EAGAIN;

  return ret;
}

// A6_DELAY_STATUS_VALIDITY
uint64_t CPipewireStream::GetNsec() const
{
  return pw_stream_get_nsec(m_stream.get());
}

void CPipewireStream::StateChanged(void* userdata,
                                   enum pw_stream_state old,
                                   enum pw_stream_state state,
                                   const char* error)
{
  auto& stream = *reinterpret_cast<CPipewireStream*>(userdata);
  auto& loop = stream.GetCore().GetContext().GetThreadLoop();

  if (state == PW_STREAM_STATE_STREAMING)
  {
    stream.m_reachedStreaming.store(true, std::memory_order_release);
    CLog::Log(LOGDEBUG, "CPipewireStream::{} - stream node {}", __FUNCTION__, stream.GetNodeId());
  }

  const auto action = GetPipewireStreamStateAction(
      stream.m_reachedStreaming.load(std::memory_order_acquire), state);
  if (action.terminal &&
      !stream.m_terminalError.exchange(
          true,
          std::memory_order_acq_rel))
  {
    CLog::Log(LOGERROR,
              "CPipewireStream::{} - stream node {} failed: {}",
              __FUNCTION__,
              stream.GetNodeId(),
              error ? error : "unknown error");

    if (action.wakeTransport)
      PublishTransportCapacity(stream.m_transportWakeup.load(std::memory_order_acquire));
  }

  loop.Signal(false);
}

void CPipewireStream::IoChanged(void* userdata, uint32_t id, void* area, uint32_t size)
{
}

void CPipewireStream::ParamChanged(void* userdata, uint32_t id, const spa_pod* param)
{
}

void CPipewireStream::AddBuffer(void* userdata, pw_buffer* buffer)
{
}

void CPipewireStream::RemoveBuffer(void* userdata, pw_buffer* buffer)
{
}

void CPipewireStream::CapacityEvent(void* userdata,
                                    uint64_t count)
{
  auto& stream =
      *reinterpret_cast<CPipewireStream*>(
          userdata);

  (void)count;

  // A6.5_RT02A_CAPACITY_EVENT
  //
  // This callback is dispatched by the ordinary PipeWire thread loop, not by
  // the RT graph process callback. Kodi's CEvent is condition-variable based
  // and may lock here; that is specifically why it is forbidden in Process().
  PublishTransportCapacity(
      stream.m_transportWakeup.load(
          std::memory_order_acquire));
}

void CPipewireStream::Process(void* userdata)
{
  auto& stream =
      *reinterpret_cast<CPipewireStream*>(
          userdata);

  if (!stream.m_running.load(std::memory_order_acquire) ||
      stream.m_discarding.load(std::memory_order_acquire))
  {
    return;
  }

  if (stream.m_realtimeTransport.IsConfigured())
  {
    // A6.5_RT_PIPEWIRE_TRANSPORT
    //
    // Sole consumer of the preallocated prepared-frame SPSC queue.
    //
    // No allocation.
    // No logging.
    // No ActiveAE call.
    // No PipeWire thread-loop lock.
    // No wait for producer acknowledgement.
    // Bracket every exit, including failed dequeue and empty submission.
    // A timing reader can never associate the new queue count with the old
    // physical receipt, or vice versa.
    struct SubmissionScope
    {
      std::atomic<uint64_t>& version;
      explicit SubmissionScope(std::atomic<uint64_t>& value) : version(value)
      {
        version.fetch_add(1);
      }
      ~SubmissionScope() { version.fetch_add(1); }
    } submission(stream.m_rtSubmissionVersion);

    pw_buffer* buffer =
        pw_stream_dequeue_buffer(
            stream.m_stream.get());

    if (!buffer)
      return;

    spa_data* spaData = PreparePipewireOutputBuffer(*buffer);
    if (!spaData)
    {
      // Even unusable buffers must be returned, with no stale media count.
      pw_stream_queue_buffer(stream.m_stream.get(), buffer);
      stream.m_rtProcessCallbacks.fetch_add(1, std::memory_order_relaxed);
      stream.m_rtUnderruns.fetch_add(1, std::memory_order_relaxed);
      return;
    }

    const uint32_t frameSize =
        stream.m_realtimeTransport.FrameSize();

    const unsigned int maxFrames =
        frameSize
            ? spaData->maxsize /
                  frameSize
            : 0;

    const unsigned int requested =
        buffer->requested
            ? buffer->requested
            : maxFrames;

    const unsigned int target =
        std::min(
            requested,
            maxFrames);

    const PipewireTransportRange physicalRange =
        stream.m_passthrough
            ? stream.m_realtimeTransport.ReadExactTracked(static_cast<uint8_t*>(spaData->data), target)
            : stream.m_realtimeTransport.ReadUpToTracked(static_cast<uint8_t*>(spaData->data), target);

    const unsigned int copied =
        physicalRange.frames;

    stream.m_rtProcessCallbacks.fetch_add(
        1,
        std::memory_order_relaxed);

    spaData->chunk->offset = 0;
    spaData->chunk->stride = frameSize;
    spaData->chunk->size =
        copied * frameSize;
    buffer->size = copied;

    const int queueResult =
        pw_stream_queue_buffer(
            stream.m_stream.get(),
            buffer);

    if (copied && queueResult >= 0)
    {
      // This is the sole physical receipt publication point.
      stream.m_realtimeTransport.PublishPhysicalSubmission(
          physicalRange);

      stream.m_rtSubmittedFrames.fetch_add(
          copied,
          std::memory_order_relaxed);
    }
    if (target && (copied < target || queueResult < 0))
    {
      stream.m_rtUnderruns.fetch_add(
          1,
          std::memory_order_relaxed);
    }

    // A6.5_RT02A_CAPACITY_EVENT
    //
    // One-way producer retry hint only. Physical graph cadence never depends
    // on ActiveAESink waking in time for this callback.
    //
    // IMPORTANT:
    // CEvent::Set() is forbidden here because Kodi's CEvent implementation
    // takes ordinary locks and drives a condition variable. PipeWire's loop
    // event is the RT -> non-RT handoff.
    stream.m_needsData.store(
        true,
        std::memory_order_release);

    if (stream.m_capacityLoop &&
        stream.m_capacityEvent)
    {
      pw_loop_signal_event(
          stream.m_capacityLoop,
          stream.m_capacityEvent);
    }

    return;
  }

  // A6.6_02_PCM_RT_TRANSPORT
  //
  // Compatibility fallback for a stream without configured realtime
  // transport. Normal CAESinkPipewire PCM and passthrough streams no longer
  // reach this branch.
  stream.m_needsData.store(
      true,
      std::memory_order_release);

  PublishTransportCapacity(
      stream.m_transportWakeup.load(
          std::memory_order_acquire));
}

void CPipewireStream::Drained(void* userdata)
{
  auto& stream = *reinterpret_cast<CPipewireStream*>(userdata);
  auto& loop = stream.GetCore().GetContext().GetThreadLoop();

  stream.SetActive(false);

  CLog::Log(LOGDEBUG, "CPipewireStream::{}", __FUNCTION__);

  loop.Signal(false);
}

pw_stream_events CPipewireStream::CreateStreamEvents()
{
  pw_stream_events streamEvents = {};
  streamEvents.version = PW_VERSION_STREAM_EVENTS;
  streamEvents.state_changed = StateChanged;
  streamEvents.io_changed = IoChanged;
  streamEvents.param_changed = ParamChanged;
  streamEvents.add_buffer = AddBuffer;
  streamEvents.remove_buffer = RemoveBuffer;
  streamEvents.process = Process;
  streamEvents.drained = Drained;

  return streamEvents;
}
