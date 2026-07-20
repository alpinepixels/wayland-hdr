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
#include "utils/log.h"

#include <stdexcept>

#include <pipewire/keys.h>
#include <spa/param/audio/format-utils.h>
#include <spa/utils/result.h>

using namespace KODI;
using namespace PIPEWIRE;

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
  int flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_INACTIVE | PW_STREAM_FLAG_MAP_BUFFERS;
  if (passthrough)
    flags |= PW_STREAM_FLAG_EXCLUSIVE;
  return static_cast<pw_stream_flags>(flags);
}

CPipewireStream::CPipewireStream(CPipewireCore& core, const PipewireStreamPolicy& policy)
  : m_core(core),
    m_streamEvents(CreateStreamEvents()),
    m_buffer(nullptr),
    m_waiting(false),
    m_running(false)
{
  m_stream.reset(pw_stream_new(core.Get(), nullptr, CreatePipewireStreamProperties(policy)));
  if (!m_stream)
  {
    CLog::Log(LOGERROR, "CPipewireStream: failed to create stream: {}", strerror(errno));
    throw std::runtime_error("CPipewireStream: failed to create stream");
  }

  pw_stream_add_listener(m_stream.get(), &m_streamListener, &m_streamEvents, this);
}

void CPipewireStream::Stop()
{
  using namespace std::chrono_literals;
  auto& loop = GetCore().GetContext().GetThreadLoop();

  // Stop blocking in Process(), nothing produces samples any more
  m_running = false;

  // If Process() is blocking, wake it up
  if (m_waiting)
  {
    loop.Accept();
    while (m_waiting)
      loop.Wait(1s);
  }
}

CPipewireStream::~CPipewireStream()
{
  spa_hook_remove(&m_streamListener);
  Stop();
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

  // Publish running before activation so an immediately delivered process
  // callback cannot observe the previous lifecycle and lose the first request.
  m_running = active;
  const int ret = pw_stream_set_active(m_stream.get(), active);
  if (ret < 0)
  {
    m_running = false;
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
    if (m_buffer)
      m_buffer->size = 0;
  }
  return m_buffer;
}

void CPipewireStream::QueueBuffer()
{
  auto& loop = GetCore().GetContext().GetThreadLoop();

  if (!m_buffer)
    return;

  pw_stream_queue_buffer(m_stream.get(), m_buffer);
  m_buffer = nullptr;

  if (m_waiting)
  {
    m_waiting = false;
    loop.Accept();
  }
}

bool CPipewireStream::NeedsData() const
{
  return m_waiting;
}

bool CPipewireStream::IsWritable() const
{
  return IsWritableState(m_running, GetState(), NeedsData());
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
  pw_stream_flush(m_stream.get(), drain);
}

uint32_t CPipewireStream::GetNodeId()
{
  return pw_stream_get_node_id(m_stream.get());
}

void CPipewireStream::UpdateProperties(spa_dict* dict)
{
  pw_stream_update_properties(m_stream.get(), dict);
}

pw_time CPipewireStream::GetTime() const
{
  pw_time time;
  pw_stream_get_time_n(m_stream.get(), &time, sizeof(time));

  return time;
}

void CPipewireStream::StateChanged(void* userdata,
                                   enum pw_stream_state old,
                                   enum pw_stream_state state,
                                   const char* error)
{
  auto& stream = *reinterpret_cast<CPipewireStream*>(userdata);
  auto& loop = stream.GetCore().GetContext().GetThreadLoop();

  CLog::Log(LOGWARNING, "PIPEWIRENEG state_changed node={} {} -> {} error='{}'", stream.GetNodeId(),
            pw_stream_state_as_string(old), pw_stream_state_as_string(state), error ? error : "");

  if (state == PW_STREAM_STATE_STREAMING)
    CLog::Log(LOGDEBUG, "CPipewireStream::{} - stream node {}", __FUNCTION__, stream.GetNodeId());

  if (state == PW_STREAM_STATE_ERROR)
    CLog::Log(LOGERROR, "PIPEWIRENEG node error node={} text='{}'", stream.GetNodeId(),
              error ? error : "");

  loop.Signal(false);
}

void CPipewireStream::IoChanged(void* userdata, uint32_t id, void* area, uint32_t size)
{
  auto& stream = *reinterpret_cast<CPipewireStream*>(userdata);
  CLog::Log(LOGWARNING, "PIPEWIRENEG io_changed node={} id={} area={} size={}",
            stream.GetNodeId(), id, area, size);
}

void CPipewireStream::ParamChanged(void* userdata, uint32_t id, const spa_pod* param)
{
  auto& stream = *reinterpret_cast<CPipewireStream*>(userdata);
  if (!param)
  {
    CLog::Log(LOGWARNING, "PIPEWIRENEG param_changed node={} id={} param=null", stream.GetNodeId(),
              id);
    return;
  }

  uint32_t mediaType = SPA_MEDIA_TYPE_unknown;
  uint32_t mediaSubtype = SPA_MEDIA_SUBTYPE_unknown;
  const int formatResult = spa_format_parse(param, &mediaType, &mediaSubtype);
  CLog::Log(LOGWARNING,
            "PIPEWIRENEG param_changed node={} id={} podType={} podSize={} parse={} mediaType={} "
            "mediaSubtype={}",
            stream.GetNodeId(), id, param->type, param->size, formatResult, mediaType,
            mediaSubtype);

  if (formatResult < 0 || mediaType != SPA_MEDIA_TYPE_audio)
    return;

  if (mediaSubtype == SPA_MEDIA_SUBTYPE_iec958)
  {
    spa_audio_info_iec958 info{};
    const int result = spa_format_audio_iec958_parse(param, &info);
    CLog::Log(LOGWARNING,
              "PIPEWIRENEG negotiated IEC958 parse={} codec={} rate={} flags={}", result,
              static_cast<uint32_t>(info.codec), info.rate, static_cast<uint32_t>(info.flags));
  }
  else if (mediaSubtype == SPA_MEDIA_SUBTYPE_raw)
  {
    spa_audio_info_raw info{};
    const int result = spa_format_audio_raw_parse(param, &info);
    CLog::Log(LOGWARNING,
              "PIPEWIRENEG negotiated PCM parse={} format={} rate={} channels={} flags={}", result,
              static_cast<uint32_t>(info.format), info.rate, info.channels,
              static_cast<uint32_t>(info.flags));
  }
}

void CPipewireStream::AddBuffer(void* userdata, pw_buffer* buffer)
{
  auto& stream = *reinterpret_cast<CPipewireStream*>(userdata);
  const spa_buffer* spaBuffer = buffer ? buffer->buffer : nullptr;
  CLog::Log(LOGWARNING, "PIPEWIRENEG add_buffer node={} buffer={} spaBuffer={} nDatas={}",
            stream.GetNodeId(), static_cast<void*>(buffer), static_cast<const void*>(spaBuffer),
            spaBuffer ? spaBuffer->n_datas : 0);
}

void CPipewireStream::RemoveBuffer(void* userdata, pw_buffer* buffer)
{
  auto& stream = *reinterpret_cast<CPipewireStream*>(userdata);
  CLog::Log(LOGWARNING, "PIPEWIRENEG remove_buffer node={} buffer={}", stream.GetNodeId(),
            static_cast<void*>(buffer));
}

void CPipewireStream::Process(void* userdata)
{
  auto& stream = *reinterpret_cast<CPipewireStream*>(userdata);
  auto& loop = stream.GetCore().GetContext().GetThreadLoop();

  if (!stream.m_processLogged)
  {
    stream.m_processLogged = true;
    CLog::Log(LOGWARNING, "PIPEWIRENEG first-process node={} running={} state={} waiting={}",
              stream.GetNodeId(), stream.m_running,
              pw_stream_state_as_string(stream.GetState()), stream.m_waiting);
  }

  // Block thread loop until there is enough data.
  // This is allowed since we are running without PW_STREAM_FLAG_RT_PROCESS.
  stream.m_waiting = stream.m_running;
  while (stream.m_waiting)
  {
    if (!stream.m_running)
    {
      stream.m_waiting = false;
      loop.Signal(false);
      return;
    }

    // Wake up AddPackets() and wait for notify from QueueBuffer()
    loop.Signal(true);
  }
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
