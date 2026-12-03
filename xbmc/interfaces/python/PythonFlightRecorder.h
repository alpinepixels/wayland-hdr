/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#pragma once

#include <cstdint>
#include <string_view>

namespace KODI::PYTHON::FLIGHT
{
// Stable sidecar operation IDs. Allocations never enter the normal recorder ring.
enum class Event : uint16_t
{
  Alloc = 1, Calloc, Free, ReallocBegin, ReallocEnd,
  RuntimeBegin = 10, RuntimeReady, RuntimeFinalizeBegin, RuntimeFinalizeEnd,
  ExecuteBegin = 20, InterpreterBegin, InterpreterReady, Reuse, ExecuteEnd,
  StopRequest, StopActionBegin, StopActionEnd, StopAdmissionClosed,
  RetireBegin, RetireEnd, Abandoned, ThreadStateNew, ThreadStateDelete,
  GilWait, GilAcquired, GilRelease, ThreadJoinBegin, ThreadJoinEnd,
  GCBefore, GCAfter, ModulesClearBegin, ModulesClearEnd, InterpreterEndBegin,
  InterpreterEndEnd, ThreadObservation, Import, Audit, HookRegister,
  HookUnregister, HookClose, NativeRegister, NativeUnregister, CallbackTarget,
  WrapperCreate, WrapperDestroy, WrapperClear, TypeCreate, TypeReuse,
  CallbackQueue, CallbackDispatch, CallbackCancel, NativeCreate, NativeDestroy,
  NativeAcquire, NativeRelease, ModuleInitBegin, ModuleInitEnd,
  StopEscalate, StopAdmissionSettled, PreambleBegin, PreambleEnd,
  GilBatch, GilCpuBatch, GilSlow, ApiBatch, ApiCpuBatch, ApiGilBatch
};

enum class Phase : uint64_t
{
  Unknown, RuntimeInit, RuntimeFinalize, Execute, InterpreterCreate,
  Script, Stop, Retire, GC, ClearModules, InterpreterEnd, ThreadJoin
};

bool DeepEnabled() noexcept;
void Start() noexcept; // Before Py_Initialize; once per process.
void RuntimeReady(bool ready) noexcept;
uint64_t Encoded(const void* p) noexcept;
uint64_t Now() noexcept;

// Mark also emits sparse numeric events into the normal recorder.
// Detail is sidecar-only; safe for native producers and detached threads.
void Mark(Event event, uint64_t a = 0, uint64_t b = 0, uint64_t size = 0,
          uint64_t aux = 0, std::string_view label = {}) noexcept;
void Detail(Event event, uint64_t a = 0, uint64_t b = 0, uint64_t size = 0,
            uint64_t aux = 0, std::string_view label = {}) noexcept;
// Called only with a valid attached state and interpreter. Observes all thread states.
void ObserveThreads() noexcept;
void ObserveCurrent() noexcept;

// Compile-time identity of the generated wrapper, not of user data.
consteval uint64_t ApiId(std::string_view name)
{
  if (name.find("__SWIG_") != std::string_view::npos)
    return 0; // Overload helper: the public dispatcher owns the call.
  uint64_t id = 14695981039346656037ULL;
  for (unsigned char ch : name)
    id = (id ^ ch) * 1099511628211ULL;
  return id;
}

class ApiScope
{
public:
  explicit ApiScope(uint64_t id) noexcept;
  ~ApiScope();
  ApiScope(const ApiScope&) = delete;
  ApiScope& operator=(const ApiScope&) = delete;
  void Release() noexcept { ++m_releases; }
  void Acquire(uint64_t wait) noexcept { ++m_acquires; m_wait += wait; }

private:
  uint64_t m_id{0};
  uint64_t m_owner, m_interp, m_state, m_phase, m_start, m_cpu;
  uint64_t m_acquires, m_releases, m_wait;
  ApiScope* m_parent;
};

class Scope
{
public:
  Scope(int invoker, Phase phase) noexcept;
  explicit Scope(Phase phase) noexcept;
  ~Scope();
  Scope(const Scope&) = delete;
  Scope& operator=(const Scope&) = delete;

private:
  uint64_t m_owner;
  uint64_t m_phase;
};
} // namespace KODI::PYTHON::FLIGHT
