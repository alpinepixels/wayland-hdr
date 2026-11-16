/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationResources.h"
#include "RendererSlotHandle.h"
#include "cores/VideoPlayer/VideoFieldProcessingRequirement.h"

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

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
  std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> outputOperation;

  constexpr RendererFieldRealizationIdentity() noexcept = default;
  RendererFieldRealizationIdentity(
      RendererFieldSelection fieldIn,
      RendererFieldPass passIn,
      std::optional<KODI::VIDEO::VideoFieldOutputOperationIdentity> outputOperationIn =
          std::nullopt) noexcept
    : field(fieldIn), pass(passIn), outputOperation(std::move(outputOperationIn))
  {
  }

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

  [[nodiscard]] bool IsQualifiedOutputOperationValid() const noexcept
  {
    if (!outputOperation)
      return true;
    if (!outputOperation->IsValid() ||
        (pass != RendererFieldPass::FIELD0 && pass != RendererFieldPass::FIELD1))
      return false;

    const uint8_t expectedOrdinal = pass == RendererFieldPass::FIELD0 ? 0 : 1;
    const bool expectedTop = outputOperation->sample.IsTopField();
    return outputOperation->sample.identity.ordinal == expectedOrdinal &&
           field == (expectedTop ? RendererFieldSelection::TOP : RendererFieldSelection::BOTTOM);
  }

  [[nodiscard]] bool operator==(const RendererFieldRealizationIdentity& other) const noexcept
  {
    return field == other.field && pass == other.pass && outputOperation == other.outputOperation;
  }

  [[nodiscard]] bool operator!=(const RendererFieldRealizationIdentity& other) const noexcept
  {
    return !(*this == other);
  }
};

struct RendererFieldRealizationSequence
{
  RendererFieldRealizationIdentity first;
  std::optional<RendererFieldRealizationIdentity> successor;
};

[[nodiscard]] inline std::optional<RendererFieldRealizationSequence>
MakeRendererFieldRealizationSequence(
    const KODI::VIDEO::VideoFieldProcessingRequirement& requirement,
    const ::VideoPictureIdentity& source,
    uint64_t rendererExecutionGeneration,
    uint64_t runtimeGeneration) noexcept
{
  RendererFieldRealizationSequence result;
  if (requirement.deinterlace != KODI::VIDEO::VideoScanDeinterlaceIntent::RENDER_BOB)
    return result;

  if (!requirement.HasCompleteRequiredFieldFacts())
    return std::nullopt;

  const auto field0 = KODI::VIDEO::MakeVideoFieldOutputOperationIdentity(
      requirement, source, rendererExecutionGeneration, runtimeGeneration, 0);
  const auto field1 = KODI::VIDEO::MakeVideoFieldOutputOperationIdentity(
      requirement, source, rendererExecutionGeneration, runtimeGeneration, 1);
  if (!field0 || !field1)
    return std::nullopt;

  result.first = {field0->sample.IsTopField() ? RendererFieldSelection::TOP
                                              : RendererFieldSelection::BOTTOM,
                  RendererFieldPass::FIELD0, field0};
  result.successor = RendererFieldRealizationIdentity{
      field1->sample.IsTopField() ? RendererFieldSelection::TOP : RendererFieldSelection::BOTTOM,
      RendererFieldPass::FIELD1, field1};
  return result;
}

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
    return slot.IsValid() && resource.IsStructurallyValid() && workGeneration != 0 &&
           fieldRealization.IsValid() && fieldRealization.IsQualifiedOutputOperationValid();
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

/*!
 * \brief Exact physical contributors consumed by one renderer work issue.
 *
 * RendererWorkIdentity remains anchored to PRIMARY: its work generation is
 * neither a presentation generation nor an auxiliary-resource generation.
 * This companion value records every independently-owned physical resource
 * that the one issue actually consumes, so completion can retain and release
 * all of them together without turning an EL into metadata on the BL.
 */
struct RendererWorkContributors
{
  PresentationResourceLease primary;
  std::vector<PresentationResourceLease> auxiliary;

  [[nodiscard]] static RendererWorkContributors SinglePrimary(
      const PresentationResourceLease& resource)
  {
    return {resource, {}};
  }

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!primary.IsStructurallyValid() || primary.role != PresentationResourceRole::PRIMARY)
      return false;

    for (const auto& resource : auxiliary)
    {
      if (!resource.IsStructurallyValid() || resource.role == PresentationResourceRole::PRIMARY)
        return false;

      for (const auto& other : auxiliary)
      {
        if (&resource == &other)
          break;
        if (resource.role == other.role || resource == other)
          return false;
      }
    }

    return true;
  }

  [[nodiscard]] std::vector<PresentationResourceLease> All() const
  {
    std::vector<PresentationResourceLease> resources;
    resources.reserve(auxiliary.size() + 1);
    resources.push_back(primary);
    resources.insert(resources.end(), auxiliary.begin(), auxiliary.end());
    return resources;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
