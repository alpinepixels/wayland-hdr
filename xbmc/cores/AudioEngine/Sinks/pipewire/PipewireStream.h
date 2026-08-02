/*
 *  Copyright (C) 2010-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>
#include <string>
#include <vector>

#include <pipewire/core.h>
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

pw_properties* CreatePipewireStreamProperties(const PipewireStreamPolicy& policy);
pw_stream_flags GetPipewireStreamFlags(bool passthrough);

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
  bool HasTerminalError() const { return m_terminalError; }
  bool SetActive(bool active);

  pw_buffer* GetBuffer();
  pw_buffer* PeekBuffer();
  void QueueBuffer();

  void Flush(bool drain);

  uint32_t GetNodeId();

  void UpdateProperties(spa_dict* dict);

  pw_time GetTime() const;

  bool NeedsData() const;
  bool IsWritable() const;
  static bool IsWritableState(bool running, pw_stream_state state, bool needsData);

private:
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

  const pw_stream_events m_streamEvents;

  spa_hook m_streamListener;

  pw_buffer* m_buffer;

  bool m_waiting;
  bool m_running;
  bool m_terminalError{false};

  struct PipewireStreamDeleter
  {
    void operator()(pw_stream* p) { pw_stream_destroy(p); }
  };

  std::unique_ptr<pw_stream, PipewireStreamDeleter> m_stream;
};

} // namespace PIPEWIRE
} // namespace KODI
