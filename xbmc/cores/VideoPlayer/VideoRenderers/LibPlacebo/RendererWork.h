/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationResources.h"
#include "RendererSlotHandle.h"

#include <cstdint>
#include <optional>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Exact identity of one backend/render operation.
 *
 * workGeneration is supplied by the operation owner. It is deliberately
 * independent from the renderer-slot, contributing-resource, execution-context
 * and logical-presentation generations.
 */
enum class RendererFieldSelection
{
  FULL,
  TOP,
  BOTTOM,
};

enum class RendererFieldPass
{
  FRAME,
  FIELD0,
  FIELD1,
};

/*!
 * \brief Exact physical realization represented by one renderer work unit.
 *
 * This is execution identity, not deinterlace policy. RenderManager remains
 * responsible for choosing the presentation field and method. The renderer
 * records which already-authorized physical field/pass this GPU work realizes.
 */
struct RendererFieldRealizationIdentity
{
  RendererFieldSelection field{RendererFieldSelection::FULL};
  RendererFieldPass pass{RendererFieldPass::FRAME};

  [[nodiscard]] constexpr bool IsValid() const noexcept
  {
    switch (field)
    {
      case RendererFieldSelection::FULL:
        // A full progressive frame cannot claim FIELD0/FIELD1 realization.
        return pass == RendererFieldPass::FRAME;

      case RendererFieldSelection::TOP:
      case RendererFieldSelection::BOTTOM:
        // FRAME is used by PresentSingle/PresentBlend.
        // FIELD0/FIELD1 are the two RenderManager Bob scheduler passes.
        return pass == RendererFieldPass::FRAME ||
               pass == RendererFieldPass::FIELD0 ||
               pass == RendererFieldPass::FIELD1;
    }

    return false;
  }

  [[nodiscard]] constexpr bool operator==(
      const RendererFieldRealizationIdentity& other) const noexcept
  {
    return field == other.field && pass == other.pass;
  }

  [[nodiscard]] constexpr bool operator!=(
      const RendererFieldRealizationIdentity& other) const noexcept
  {
    return !(*this == other);
  }
};

[[nodiscard]] constexpr std::optional<RendererFieldRealizationIdentity>
MakeRendererFieldRealizationIdentity(bool top,
                                     bool bottom,
                                     bool field0,
                                     bool field1) noexcept
{
  // Physical field and scheduler pass are independently single-valued.
  if ((top && bottom) || (field0 && field1))
    return std::nullopt;

  RendererFieldRealizationIdentity realization;

  if (top)
    realization.field = RendererFieldSelection::TOP;
  else if (bottom)
    realization.field = RendererFieldSelection::BOTTOM;

  if (field0)
    realization.pass = RendererFieldPass::FIELD0;
  else if (field1)
    realization.pass = RendererFieldPass::FIELD1;

  // This also rejects FULL/FIELD0 and FULL/FIELD1.
  if (!realization.IsValid())
    return std::nullopt;

  return realization;
}

struct RendererWorkIdentity
{
  RendererSlotHandle slot;
  PresentationResourceLease resource;
  uint64_t workGeneration{};
  RendererFieldRealizationIdentity fieldRealization{};

  [[nodiscard]] bool IsValid() const
  {
    return slot.IsValid() && resource.IsStructurallyValid() &&
           workGeneration != 0 && fieldRealization.IsValid();
  }

  [[nodiscard]] bool operator==(const RendererWorkIdentity& other) const
  {
    return slot == other.slot && resource == other.resource &&
           workGeneration == other.workGeneration &&
           fieldRealization == other.fieldRealization;
  }

  [[nodiscard]] bool operator!=(const RendererWorkIdentity& other) const
  {
    return !(*this == other);
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
