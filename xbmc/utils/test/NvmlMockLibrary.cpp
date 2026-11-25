/*
 * Test-only minimal NVML ABI shim. Values are deterministic and use the public C ABI.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <unistd.h>

extern "C"
{
  std::atomic<unsigned int> kodiNvmlInitCalls{};
  std::atomic<unsigned int> kodiNvmlShutdownCalls{};
  unsigned int kodiNvmlMockInitCalls()
  {
    return kodiNvmlInitCalls.load();
  }
  void kodiNvmlMockResetInitCalls()
  {
    kodiNvmlInitCalls.store(0);
  }
  unsigned int kodiNvmlMockShutdownCalls()
  {
    return kodiNvmlShutdownCalls.load();
  }
  void kodiNvmlMockResetShutdownCalls()
  {
    kodiNvmlShutdownCalls.store(0);
  }

  using Device = void*;
  using Return = int;

#ifdef KODI_NVML_MOCK_V1
  Return nvmlInit()
#else
  Return nvmlInit_v2()
#endif
  {
    ++kodiNvmlInitCalls;
    return std::getenv("KODI_TEST_NVML_INIT_FAILURE") ? 9 : 0;
  }
  Return nvmlShutdown()
  {
    ++kodiNvmlShutdownCalls;
    return std::getenv("KODI_TEST_NVML_SHUTDOWN_FAILURE") ? 1 : 0;
  }

#ifndef KODI_NVML_MOCK_NO_HANDLE
#ifdef KODI_NVML_MOCK_V1
  Return nvmlDeviceGetHandleByPciBusId(const char* pci, Device* device)
#else
  Return nvmlDeviceGetHandleByPciBusId_v2(const char* pci, Device* device)
#endif
  {
    if (std::getenv("KODI_TEST_NVML_GPU_LOST"))
      return 15;
    if (!pci || std::strcmp(pci, "0000:03:00.0") != 0 || !device)
      return 2;
    *device = reinterpret_cast<Device>(static_cast<uintptr_t>(1));
    return 0;
  }
#endif

  Return nvmlDeviceGetName(Device, char* name, unsigned int length)
  {
    constexpr char value[] = "NVIDIA Mock GPU";
    if (!name || length < sizeof(value))
      return 2;
    std::memcpy(name, value, sizeof(value));
    return 0;
  }

  struct Utilization
  {
    unsigned int gpu;
    unsigned int memory;
  };
  Return nvmlDeviceGetUtilizationRates(Device, Utilization* value)
  {
    if (!value)
      return 2;
    *value = {44, 25};
    return 0;
  }

  struct Memory
  {
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
  };
  Return nvmlDeviceGetMemoryInfo(Device, Memory* value)
  {
    if (!value)
      return 2;
    *value = {8ULL * 1024 * 1024 * 1024, 6ULL * 1024 * 1024 * 1024, 2ULL * 1024 * 1024 * 1024};
    return 0;
  }

#ifndef KODI_NVML_MOCK_PARTIAL
  Return nvmlDeviceGetTemperature(Device, unsigned int sensor, unsigned int* value)
  {
    if (!value || sensor != 0)
      return 2;
    *value = 61;
    return 0;
  }

  Return nvmlDeviceGetPowerUsage(Device, unsigned int* value)
  {
    if (std::getenv("KODI_TEST_NVML_POWER_PERMISSION"))
      return 4;
    if (!value)
      return 2;
    *value = 123450;
    return 0;
  }

  Return nvmlDeviceGetClockInfo(Device, unsigned int type, unsigned int* value)
  {
    if (!value)
      return 2;
    *value = type == 0 ? 1777 : (type == 2 ? 1001 : 0);
    return type == 0 || type == 2 ? 0 : 3;
  }
#endif

  struct ProcessUtilization
  {
    unsigned int pid;
    unsigned long long timestamp;
    unsigned int sm;
    unsigned int memory;
    unsigned int encoder;
    unsigned int decoder;
  };
  Return nvmlDeviceGetProcessUtilization(Device,
                                         ProcessUtilization* samples,
                                         unsigned int* count,
                                         unsigned long long lastSeenTimestamp)
  {
    constexpr unsigned long long timestamp = 987654321;
    if (!samples || !count)
      return 2;
    if (lastSeenTimestamp >= timestamp + 1)
      return 6;
    if (*count == 0)
      return 7;
    if (lastSeenTimestamp == 0)
    {
      samples[0] = {static_cast<unsigned int>(getpid()), timestamp - 1, 68, 30, 0, 21};
      if (*count > 1)
      {
        samples[1] = {static_cast<unsigned int>(getpid()), timestamp, 70, 30, 0, 33};
        *count = 2;
      }
      else
        *count = 1;
    }
    else
    {
      samples[0] = {static_cast<unsigned int>(getpid()), timestamp + 1, 70, 30, 0, 33};
      *count = 1;
    }
    return 0;
  }
}
