/*
 *  Copyright (C) 2010-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <memory>
#include <atomic>
#include <cstdint>

#include <pipewire/core.h>

namespace KODI
{
namespace PIPEWIRE
{

class CPipewireContext;

class CPipewireCore
{
public:
  explicit CPipewireCore(CPipewireContext& context);
  CPipewireCore() = delete;
  ~CPipewireCore();

  pw_core* Get() const { return m_core.get(); }

  static constexpr bool IsCoreError(uint32_t id) { return id == PW_ID_CORE; }

  CPipewireContext& GetContext() const { return m_context; }

  void Sync();
  int GetSync() const { return m_sync; }
  bool IsConnectionLost() const { return m_connectionLost.load(std::memory_order_acquire); }

private:
  static void OnCoreDone(void* userdata, uint32_t id, int seq);
  static void OnCoreError(void* userdata,
                          uint32_t id,
                          int seq,
                          int res,
                          const char* message);

  static pw_core_events CreateCoreEvents();

  CPipewireContext& m_context;

  const pw_core_events m_coreEvents;

  spa_hook m_coreListener;

  struct PipewireCoreDeleter
  {
    void operator()(pw_core* p) { pw_core_disconnect(p); }
  };

  std::unique_ptr<pw_core, PipewireCoreDeleter> m_core;

  int m_sync{0};
  std::atomic_bool m_connectionLost{false};
};

} // namespace PIPEWIRE
} // namespace KODI
