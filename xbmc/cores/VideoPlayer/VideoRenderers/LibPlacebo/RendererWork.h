/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationResources.h"
#include "RendererSlotHandle.h"

#include <cstdint>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Exact identity of one backend/render operation.
 *
 * workGeneration is supplied by the operation owner. It is deliberately
 * independent from the renderer-slot, contributing-resource, execution-context
 * and logical-presentation generations.
 */
struct RendererWorkIdentity
{
  RendererSlotHandle slot;
  PresentationResourceLease resource;
  uint64_t workGeneration{};

  [[nodiscard]] bool IsValid() const
  {
    return slot.IsValid() && resource.IsStructurallyValid() && workGeneration != 0;
  }

  [[nodiscard]] bool operator==(const RendererWorkIdentity& other) const
  {
    return slot == other.slot && resource == other.resource &&
           workGeneration == other.workGeneration;
  }

  [[nodiscard]] bool operator!=(const RendererWorkIdentity& other) const
  {
    return !(*this == other);
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
