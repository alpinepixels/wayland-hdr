/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "LibplaceboExecutionDomain.h"
#include "PresentationResources.h"

#include <cstdint>
#include <optional>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{

//! Exact resource probe identity; this does not grant frame or presentation ownership.
struct LibplaceboResourcePreparationIdentity
{
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboExecutionDomain executionDomain;
  VideoPictureIdentity sourcePicture;
  uint64_t preparationSequence{};
  //! Exact owning renderer graph: OpenGL renderer execution generation or Vulkan runtime graph generation.
  uint64_t graphGeneration{};

  [[nodiscard]] bool IsValid() const noexcept
  {
    return executionContext.IsValid() && executionDomain.IsValid() &&
           sourcePicture.IsPresentationAdmissible() && preparationSequence != 0 &&
           graphGeneration != 0;
  }

  [[nodiscard]] bool operator==(const LibplaceboResourcePreparationIdentity& other) const noexcept
  {
    return executionContext == other.executionContext && executionDomain == other.executionDomain &&
           sourcePicture == other.sourcePicture && preparationSequence == other.preparationSequence &&
           graphGeneration == other.graphGeneration;
  }
};

//! Import identity distinguishes an already admitted presentation resource from a probe resource.
struct LibplaceboResourceIdentity
{
  PresentationResourceLease presentation;
  std::optional<LibplaceboResourcePreparationIdentity> preparation;

  LibplaceboResourceIdentity() = default;
  LibplaceboResourceIdentity(PresentationResourceLease lease) : presentation(std::move(lease)) {}

  [[nodiscard]] static LibplaceboResourceIdentity ForPreparation(
      const LibplaceboResourcePreparationIdentity& identity)
  {
    LibplaceboResourceIdentity result;
    result.preparation = identity;
    return result;
  }

  [[nodiscard]] bool IsStructurallyValid() const noexcept
  {
    return (presentation.IsStructurallyValid() && !preparation) ||
           (!presentation.IsStructurallyValid() && preparation && preparation->IsValid());
  }

  [[nodiscard]] bool IsPreparation() const noexcept
  {
    return !presentation.IsStructurallyValid() && preparation && preparation->IsValid();
  }

  [[nodiscard]] bool IsPresentation() const noexcept
  {
    return presentation.IsStructurallyValid() && !preparation;
  }

  [[nodiscard]] bool operator==(const LibplaceboResourceIdentity& other) const noexcept
  {
    return presentation == other.presentation && preparation == other.preparation;
  }

  [[nodiscard]] bool operator==(const PresentationResourceLease& other) const noexcept
  {
    return IsPresentation() && presentation == other;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
