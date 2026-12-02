# Copyright (C) 2026 Team Kodi
# SPDX-License-Identifier: GPL-2.0-or-later

# Compile a third-party add-on without importing Kodi's internal namespaces.
foreach(required IN ITEMS CXX NM SDK_INCLUDE TEST_DIR)
  if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
    message(FATAL_ERROR "Missing ${required}")
  endif()
endforeach()

file(MAKE_DIRECTORY "${TEST_DIR}")

set(source "${TEST_DIR}/addon.cpp")
set(library "${TEST_DIR}/addon.so")

file(WRITE "${source}" [=[
#include <kodi/AddonBase.h>

class SmokeAddon : public kodi::addon::CAddonBase
{
};

ADDONCREATOR(SmokeAddon)
]=])

file(REMOVE "${library}")

execute_process(
  COMMAND "${CXX}"
          -std=c++20
          -DTARGET_POSIX
          -DTARGET_LINUX
          -DBUILD_KODI_ADDON
          -fvisibility=hidden
          -fPIC
          -shared
          "-I${SDK_INCLUDE}"
          "${source}"
          -o "${library}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE output
  ERROR_VARIABLE error)

if(NOT "${result}" STREQUAL "0")
  message(FATAL_ERROR
          "External add-on compilation failed:\n${output}${error}")
endif()

execute_process(
  COMMAND "${NM}" -D --defined-only "${library}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE symbols
  ERROR_VARIABLE error)

if(NOT "${result}" STREQUAL "0")
  message(FATAL_ERROR "Cannot inspect add-on exports: ${error}")
endif()

foreach(symbol IN ITEMS
    ADDON_Create
    ADDON_GetTypeVersion
    ADDON_GetTypeMinVersion
    ADDON_GetVFSOperations)

  if(NOT symbols MATCHES "(^|\n)[^\n]*[ \t]${symbol}(\n|$)")
    message(FATAL_ERROR "Missing external add-on export: ${symbol}")
  endif()

  message(STATUS "Verified ${symbol}")
endforeach()

message(STATUS
        "External SDK add-on smoke test passed: ${SDK_INCLUDE}")
