/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PlatformPosix.h"
#include "application/AppEnvironment.h"
#include "application/AppParamParser.h"
#include "platform/xbmc.h"

#if defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
#include "platform/linux/AppParamParserLinux.h"
#endif

#ifdef TARGET_WEBOS
#include "platform/linux/AppParamParserWebOS.h"
#endif

#include <cstdio>
#include <cstring>
#include <errno.h>
#include <locale.h>
#include <signal.h>

#include <sys/resource.h>

namespace
{
extern "C" void XBMC_POSIX_HandleSignal(int sig)
{
  // Setting an atomic flag is one of the only useful things that is permitted by POSIX
  // in signal handlers
  CPlatformPosix::RequestQuit();
}
} // namespace

// Apply only to the glibc Linux application, before application initialization.
#include <cstdlib>
#include <cstring>

#if defined(__linux__) && defined(__GLIBC__)
#include <malloc.h>

namespace
{
bool HasExplicitAllocatorConfiguration()
{
  constexpr const char* settings[] = {
      "MALLOC_ARENA_MAX", "MALLOC_ARENA_TEST", "MALLOC_CHECK_", "MALLOC_MMAP_MAX_",
      "MALLOC_MMAP_THRESHOLD_", "MALLOC_PERTURB_", "MALLOC_TOP_PAD_", "MALLOC_TRIM_THRESHOLD_",
      "LD_PRELOAD"};
  for (const char* setting : settings)
  {
    if (std::getenv(setting) != nullptr)
      return true;
  }
  const char* tunables = std::getenv("GLIBC_TUNABLES");
  return tunables && std::strstr(tunables, "glibc.malloc.");
}

void ConfigureLinuxAllocatorPolicy()
{
  const char* policy = std::getenv("KODI_LINUX_ALLOCATOR_POLICY");
  if ((policy && std::strcmp(policy, "1") != 0) || HasExplicitAllocatorConfiguration())
    return;

  // Keep large transient allocations independently releasable instead of
  // allowing glibc's dynamic threshold to grow the long-lived arenas.
  // Failure is non-fatal: the default allocator policy remains usable.
  (void)mallopt(M_MMAP_THRESHOLD, 128 * 1024);
}
} // namespace
#endif

int main(int argc, char* argv[])
{
#if defined(__linux__) && defined(__GLIBC__)
  ConfigureLinuxAllocatorPolicy();
#endif

#if defined(_DEBUG)
  struct rlimit rlim;
  rlim.rlim_cur = rlim.rlim_max = RLIM_INFINITY;
  if (setrlimit(RLIMIT_CORE, &rlim) == -1)
    fprintf(stderr, "Failed to set core size limit (%s).\n", strerror(errno));
#endif

  // Set up global SIGINT/SIGHUP/SIGTERM handler
  struct sigaction signalHandler;
  std::memset(&signalHandler, 0, sizeof(signalHandler));
  signalHandler.sa_handler = &XBMC_POSIX_HandleSignal;
  signalHandler.sa_flags = SA_RESTART;
  sigaction(SIGINT, &signalHandler, nullptr);
  sigaction(SIGHUP, &signalHandler, nullptr);
  sigaction(SIGTERM, &signalHandler, nullptr);

  setlocale(LC_NUMERIC, "C");

#ifdef TARGET_WEBOS
  CAppParamParserWebOS appParamParser;
#elif defined(TARGET_LINUX) || defined(TARGET_FREEBSD)
  CAppParamParserLinux appParamParser;
#else
  CAppParamParser appParamParser;
#endif
  if (!appParamParser.Parse(argv, argc))
  {
    std::fprintf(stderr, "Kodi command-line error: %s\n", appParamParser.GetParseError().c_str());
    return 2;
  }

  CAppEnvironment::SetUp(appParamParser.GetAppParams());
  int status = XBMC_Run(true);
  CAppEnvironment::TearDown();

  return status;
}
