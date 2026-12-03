/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <Python.h>

#include "PythonFlightRecorder.h"
#include "utils/FlightRecorder.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>

#if defined(__linux__)
#include <bit>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

namespace KODI::PYTHON::FLIGHT
{
namespace
{
thread_local uint64_t owner = 0;
thread_local uint64_t phase = 0;
std::atomic<bool> runtimeReady{false};

#if defined(__linux__)
// Append-only, fixed records, little-endian. No pointer-valued roots, dynamic
// allocations, Python object ownership, locks or logging in allocator callbacks.
struct Header
{
  char magic[8];
  uint64_t version;
  uint64_t recordSize;
  uint64_t capacity;
  std::atomic<uint64_t> attempted;
  uint64_t pid;
  uint64_t flags;
  uint64_t reserved;
};
struct Record
{
  std::atomic<uint64_t> commit;
  uint64_t ns, event, invoker, state, interpreter, phase, domain;
  uint64_t a, b, size, aux, tid;
  char label[24];
};
static_assert(sizeof(Header) == 64 && sizeof(Record) == 128);
static_assert(std::atomic<uint64_t>::is_always_lock_free);
std::atomic<Header*> capture{nullptr};
thread_local uint64_t tid = 0;
thread_local bool inRecorder = false;
thread_local unsigned allocatorDepth = 0;

PyThreadState* Current() noexcept
{
#if PY_VERSION_HEX >= 0x030D0000
  return runtimeReady.load(std::memory_order_relaxed) ? PyThreadState_GetUnchecked() : nullptr;
#else
  return nullptr; // No private API on older supported Python versions.
#endif
}

uint64_t Write(Event event, uint64_t domain, uint64_t a, uint64_t b,
               uint64_t size, uint64_t aux, std::string_view label,
               PyThreadState* observed = nullptr, uint64_t interpreter = 0) noexcept
{
  Header* h = capture.load(std::memory_order_acquire);
  if (!h || inRecorder)
    return 0;
  inRecorder = true;
  const uint64_t index = h->attempted.fetch_add(1, std::memory_order_relaxed);
  if (index >= h->capacity)
  {
    inRecorder = false;
    return 0;
  }
  auto* records = reinterpret_cast<Record*>(h + 1);
  // Each writer owns a distinct record. Publish the commit word last.
  auto* r = ::new (static_cast<void*>(records + index)) Record{};
  r->ns = Now();
  r->event = static_cast<uint64_t>(event);
  r->invoker = owner;
  r->state = Encoded(observed ? observed : Current());
  r->interpreter = interpreter;
  r->phase = phase;
  r->domain = domain;
  r->a = a;
  r->b = b;
  r->size = size;
  r->aux = aux;
  if (!tid)
    tid = static_cast<uint64_t>(syscall(SYS_gettid));
  r->tid = tid;
  const auto length = label.size() < sizeof(r->label) ? label.size() : sizeof(r->label);
  if (length)
    std::memcpy(r->label, label.data(), length);
  r->commit.store(index + 1, std::memory_order_release);
  inRecorder = false;
  return index + 1;
}

struct Allocator
{
  PyMemAllocatorEx previous{};
  uint64_t domain{};
};
Allocator allocators[3];

void* Malloc(void* ctx, size_t size) noexcept
{
  auto& a = *static_cast<Allocator*>(ctx);
  ++allocatorDepth;
  void* p = a.previous.malloc(a.previous.ctx, size);
  Write(Event::Alloc, a.domain, Encoded(p), 0, size, allocatorDepth, {});
  --allocatorDepth;
  return p;
}
void* Calloc(void* ctx, size_t count, size_t size) noexcept
{
  auto& a = *static_cast<Allocator*>(ctx);
  ++allocatorDepth;
  void* p = a.previous.calloc(a.previous.ctx, count, size);
  const uint64_t total = size && count > std::numeric_limits<size_t>::max() / size
                             ? 0 : count * size;
  Write(Event::Calloc, a.domain, Encoded(p), 0, total, allocatorDepth, {});
  --allocatorDepth;
  return p;
}
void Free(void* ctx, void* p) noexcept
{
  auto& a = *static_cast<Allocator*>(ctx);
  ++allocatorDepth;
  if (p)
    Write(Event::Free, a.domain, Encoded(p), 0, 0, allocatorDepth, {});
  a.previous.free(a.previous.ctx, p);
  --allocatorDepth;
}
void* Realloc(void* ctx, void* p, size_t size) noexcept
{
  auto& a = *static_cast<Allocator*>(ctx);
  ++allocatorDepth;
  // Record before the old address can be reused. Failure restores old ownership
  // in the analyser; success creates a new extent even when the address is unchanged.
  const uint64_t old = Encoded(p);
  const uint64_t token = Write(Event::ReallocBegin, a.domain, old, 0, size, allocatorDepth, {});
  void* result = a.previous.realloc(a.previous.ctx, p, size);
  Write(Event::ReallocEnd, a.domain, old, Encoded(result), size, token, {});
  --allocatorDepth;
  return result;
}

int Audit(const char* event, PyObject* args, void*) noexcept
{
  // No arbitrary Python code, exception manipulation or logging in audit hooks.
  if (!DeepEnabled())
    return 0;
  if (std::strcmp(event, "import") == 0)
  {
    std::string_view name;
    if (PyTuple_Check(args) && PyTuple_GET_SIZE(args) > 0)
    {
      PyObject* obj = PyTuple_GET_ITEM(args, 0);
      if (PyUnicode_Check(obj) && PyUnicode_IS_COMPACT_ASCII(obj))
        name = {reinterpret_cast<const char*>(PyUnicode_1BYTE_DATA(obj)),
                static_cast<size_t>(PyUnicode_GET_LENGTH(obj))};
    }
    ObserveCurrent();
    Detail(Event::Import, 0, 0, name.size(), 0, name);
  }
  else if (std::strncmp(event, "_thread.", 8) == 0 ||
           std::strcmp(event, "cpython.PyInterpreterState_New") == 0 ||
           std::strcmp(event, "cpython.PyInterpreterState_Clear") == 0 ||
           std::strcmp(event, "ctypes.dlopen") == 0)
  {
    // Do not record filenames, arguments, tokens, URLs or script contents.
    Detail(Event::Audit, 0, 0, 0, 0, event);
  }
  return 0;
}

void ForkChild() noexcept
{
  // Inherited allocator wrappers must forward, but children must not publish
  // into the parent's trace. No Python calls from this atfork callback.
  capture.store(nullptr, std::memory_order_relaxed);
  runtimeReady.store(false, std::memory_order_relaxed);
}
#endif
} // namespace

uint64_t Encoded(const void* p) noexcept
{
  // Null is zero. Complemented canonical userspace addresses are not roots.
  return p ? ~static_cast<uint64_t>(reinterpret_cast<uintptr_t>(p)) : 0;
}
uint64_t Now() noexcept
{
#if defined(__linux__)
  timespec ts{};
  if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
    return uint64_t(ts.tv_sec) * 1000000000ULL + uint64_t(ts.tv_nsec);
#endif
  return 0;
}

bool DeepEnabled() noexcept
{
#if defined(__linux__)
  return capture.load(std::memory_order_relaxed) != nullptr;
#else
  return false;
#endif
}

void Start() noexcept
{
#if defined(__linux__)
  const char* path = std::getenv("KODI_PYTHON_FLIGHT_PATH");
  if (!path || !*path || DeepEnabled())
    return;
  if constexpr (std::endian::native != std::endian::little)
    return;
  uint64_t capacity = 8000000;
  if (const char* value = std::getenv("KODI_PYTHON_FLIGHT_EVENTS"))
  {
    char* end = nullptr;
    const auto requested = std::strtoull(value, &end, 10);
    if (!end || *end || requested < 1024 || requested > 32000000)
      return;
    capacity = requested;
  }
  const uint64_t bytes = sizeof(Header) + capacity * sizeof(Record);
  int fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0)
    return;
  // Reserve actual storage before enabling callbacks; no SIGBUS on ordinary
  // out-of-space during recording. An incomplete header is a failed capture.
  if (posix_fallocate(fd, 0, static_cast<off_t>(bytes)) != 0)
  {
    close(fd);
    return;
  }
  void* mapping = mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  close(fd);
  if (mapping == MAP_FAILED)
    return;
  auto* h = ::new (mapping) Header{};
  std::memcpy(h->magic, "KPYFL001", 8);
  h->version = 1;
  h->recordSize = sizeof(Record);
  h->capacity = capacity;
  h->pid = static_cast<uint64_t>(getpid());
  if (pthread_atfork(nullptr, nullptr, ForkChild) != 0)
    return;
  capture.store(h, std::memory_order_release);

  // Pre-initialization selects the actual allocator from the Python
  // configuration/environment. Installing before that selection loses hooks.
  // This opt-in path uses the same Python (non-isolated) preconfig as Py_Initialize.
  PyPreConfig config;
  PyPreConfig_InitPythonConfig(&config);
  const PyStatus status = Py_PreInitialize(&config);
  if (PyStatus_Exception(status))
    return;

  // Install before initialization. Preserve all previous allocator functions
  // and their contexts (including debug hooks); never replace them with malloc.
  const PyMemAllocatorDomain domains[] = {PYMEM_DOMAIN_RAW, PYMEM_DOMAIN_MEM,
                                         PYMEM_DOMAIN_OBJ};
  for (uint64_t i = 0; i < 3; ++i)
  {
    auto& a = allocators[i];
    a.domain = i + 1;
    PyMem_GetAllocator(domains[i], &a.previous);
    PyMemAllocatorEx wrapper{&a, Malloc, Calloc, Realloc, Free};
    PyMem_SetAllocator(domains[i], &wrapper);
  }
  h->flags = 1;
#if PY_VERSION_HEX >= 0x03080000
  if (PySys_AddAuditHook(Audit, nullptr) == 0)
    h->flags |= 2;
#endif
#endif
}

void RuntimeReady(bool ready) noexcept
{
#if defined(__linux__)
  if (ready && DeepEnabled())
  {
    const PyMemAllocatorDomain domains[] = {PYMEM_DOMAIN_RAW, PYMEM_DOMAIN_MEM, PYMEM_DOMAIN_OBJ};
    for (uint64_t i = 0; i < 3; ++i)
    {
      PyMemAllocatorEx current{};
      PyMem_GetAllocator(domains[i], &current);
      if (current.ctx == &allocators[i] && current.malloc == Malloc &&
          current.calloc == Calloc && current.realloc == Realloc && current.free == Free)
        capture.load()->flags |= (uint64_t{1} << (i + 2));
    }
  }
#endif
  runtimeReady.store(ready, std::memory_order_relaxed);
}

void Detail(Event event, uint64_t a, uint64_t b, uint64_t size, uint64_t aux,
            std::string_view label) noexcept
{
#if defined(__linux__)
  Write(event, 0, a, b, size, aux, label);
#endif
}

void Mark(Event event, uint64_t a, uint64_t b, uint64_t size, uint64_t aux,
          std::string_view label) noexcept
{
  Detail(event, a, b, size, aux, label);
  using namespace KODI::UTILS;
  if (FlightRecorderIsEnabled())
    RecordFlightEvent(FlightComponent::PYTHON_LIFECYCLE, FlightEvent::STATE, 0,
                      static_cast<uint16_t>(event), {owner, phase, a, b, size, aux});
}

void ObserveCurrent() noexcept
{
#if defined(__linux__) && PY_VERSION_HEX >= 0x030D0000
  if (!DeepEnabled())
    return;
  if (auto* state = Current())
  {
    const int64_t id = PyInterpreterState_GetID(PyThreadState_GetInterpreter(state));
    Write(Event::ThreadObservation, 0, 0, 0, 0, 0, {}, state,
          id >= 0 ? uint64_t(id) + 1 : 0);
  }
#endif
}
void ObserveThreads() noexcept
{
#if defined(__linux__) && PY_VERSION_HEX >= 0x030D0000
  if (!DeepEnabled())
    return;
  if (auto* state = Current())
  {
    auto* interp = PyThreadState_GetInterpreter(state);
    const int64_t id = PyInterpreterState_GetID(interp);
    for (auto* s = PyInterpreterState_ThreadHead(interp); s; s = PyThreadState_Next(s))
      Write(Event::ThreadObservation, 0, 0, 0, 0, 0, {}, s,
            id >= 0 ? uint64_t(id) + 1 : 0);
  }
#endif
}

Scope::Scope(int invoker, Phase p) noexcept : m_owner(owner), m_phase(phase)
{
  owner = invoker >= 0 ? uint64_t(invoker) + 1 : 0;
  phase = static_cast<uint64_t>(p);
}
Scope::Scope(Phase p) noexcept : m_owner(owner), m_phase(phase)
{
  phase = static_cast<uint64_t>(p);
}
Scope::~Scope()
{
  owner = m_owner;
  phase = m_phase;
}
} // namespace KODI::PYTHON::FLIGHT
