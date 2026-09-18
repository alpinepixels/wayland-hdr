/* Test-qualifier-only logging stubs. The host executable never initializes Kodi logging. */
#include "utils/log.h"

#include <cstdint>

CLog& CLog::GetInstance()
{
  alignas(CLog) static unsigned char storage[sizeof(CLog)];
  return *reinterpret_cast<CLog*>(storage);
}

spdlog::level::level_enum CLog::MapLogLevel(int level)
{
  return static_cast<spdlog::level::level_enum>(level);
}

bool CLog::CanLogComponent(uint32_t) const
{
  return false;
}

void CLog::FormatAndLogInternal(spdlog::level::level_enum,
                                uint32_t,
                                fmt::string_view,
                                fmt::format_args)
{
}

void CLog::FormatAndLogInternal(const std::string&,
                                spdlog::level::level_enum,
                                fmt::string_view,
                                fmt::format_args)
{
}
