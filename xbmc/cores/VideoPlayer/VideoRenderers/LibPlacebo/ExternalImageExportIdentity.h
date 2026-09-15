/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

struct ExternalImageExportIdentity
{
  uint64_t sequence{};
  uint64_t sourceResourceId{};

  [[nodiscard]] bool IsValid() const { return sequence != 0 && sourceResourceId != 0; }

  [[nodiscard]] bool operator==(const ExternalImageExportIdentity& other) const
  {
    return sequence == other.sequence && sourceResourceId == other.sourceResourceId;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
