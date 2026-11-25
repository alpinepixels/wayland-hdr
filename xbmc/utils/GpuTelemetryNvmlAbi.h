/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <type_traits>

namespace KODI::UTILS::NVML_ABI
{
using Return = int;
using Device = void*;

// Values from NVIDIA's public nvmlReturn_t enum. Keep unknown values non-fatal;
// only the explicitly transient conditions trigger library/device recovery.
inline constexpr Return SUCCESS = 0;
inline constexpr Return ERROR_UNINITIALIZED = 1;
inline constexpr Return ERROR_DRIVER_NOT_LOADED = 9;
inline constexpr Return ERROR_GPU_IS_LOST = 15;

struct Utilization
{
  unsigned int gpu;
  unsigned int memory;
};

struct Memory
{
  unsigned long long total;
  unsigned long long free;
  unsigned long long used;
};

struct ProcessUtilization
{
  unsigned int pid;
  unsigned long long timestamp;
  unsigned int sm;
  unsigned int memory;
  unsigned int encoder;
  unsigned int decoder;
};

using Init = Return (*)();
using Shutdown = Return (*)();
using GetByPci = Return (*)(const char*, Device*);
using GetName = Return (*)(Device, char*, unsigned int);
using GetUtilization = Return (*)(Device, Utilization*);
using GetMemory = Return (*)(Device, Memory*);
using GetTemperature = Return (*)(Device, unsigned int, unsigned int*);
using GetPower = Return (*)(Device, unsigned int*);
using GetClock = Return (*)(Device, unsigned int, unsigned int*);
using GetProcessUtilization = Return (*)(Device,
                                         ProcessUtilization*,
                                         unsigned int*,
                                         unsigned long long);

static_assert(sizeof(Utilization) == 8);
static_assert(sizeof(Memory) == 24);
static_assert(offsetof(Memory, free) == 8);
static_assert(offsetof(Memory, used) == 16);
constexpr std::size_t AlignUp(std::size_t size, std::size_t alignment)
{
  return (size + alignment - 1) / alignment * alignment;
}
static_assert(offsetof(ProcessUtilization, timestamp) ==
              AlignUp(sizeof(unsigned int), alignof(unsigned long long)));
static_assert(offsetof(ProcessUtilization, sm) ==
              offsetof(ProcessUtilization, timestamp) + sizeof(unsigned long long));
static_assert(offsetof(ProcessUtilization, decoder) ==
              offsetof(ProcessUtilization, encoder) + sizeof(unsigned int));
static_assert(sizeof(ProcessUtilization) ==
              AlignUp(offsetof(ProcessUtilization, decoder) + sizeof(unsigned int),
                      alignof(unsigned long long)));
static_assert(std::is_same_v<Return, int>);
static_assert(sizeof(Device) == sizeof(void*));
} // namespace KODI::UTILS::NVML_ABI
