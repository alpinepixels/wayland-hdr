/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/VideoFrameIdentity.h"
#include "cores/VideoPlayer/VideoRenderers/RenderFrameHandle.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Semantic contribution of one resource to a logical presentation. */
enum class PresentationResourceRole
{
  PRIMARY,
  ENHANCEMENT_LAYER,
  SECONDARY_VIEW,
  ALPHA,
};

/*!\brief Opaque, externally-assigned identity for a non-primary resource lease. */
struct PresentationResourceLeaseIdentity
{
  uint64_t resourceId{};
  uint64_t lifetimeGeneration{};

  [[nodiscard]] bool IsValid() const { return resourceId != 0 && lifetimeGeneration != 0; }

  [[nodiscard]] bool operator==(const PresentationResourceLeaseIdentity& other) const
  {
    return resourceId == other.resourceId && lifetimeGeneration == other.lifetimeGeneration;
  }
};

/*!\brief One independently-owned resource contributing to a presentation.
 *
 * The implemented Phase-14 path uses only PRIMARY with primaryHandle. Future
 * auxiliary resources retain an externally-assigned lease identity instead of
 * requiring another VideoPictureIdentity or pretending to be a render slot.
 */
struct PresentationResourceLease
{
  PresentationResourceRole role{PresentationResourceRole::PRIMARY};
  std::optional<RenderFrameHandle> primaryHandle;
  std::optional<PresentationResourceLeaseIdentity> auxiliaryIdentity;

  [[nodiscard]] static PresentationResourceLease Primary(const RenderFrameHandle& handle)
  {
    return {PresentationResourceRole::PRIMARY, handle, std::nullopt};
  }

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (role == PresentationResourceRole::PRIMARY)
      return primaryHandle.has_value() && primaryHandle->HasGeneration() &&
             primaryHandle->index >= 0 && !auxiliaryIdentity.has_value();

    return !primaryHandle.has_value() && auxiliaryIdentity.has_value() &&
           auxiliaryIdentity->IsValid();
  }

  [[nodiscard]] bool operator==(const PresentationResourceLease& other) const
  {
    return role == other.role && primaryHandle == other.primaryHandle &&
           auxiliaryIdentity == other.auxiliaryIdentity;
  }
};

/*!\brief One logical presentation and all independently-owned contributors.
 *
 * This value does not implement multi-resource rendering. It only reserves the
 * ownership shape: one primary RenderFrameHandle today and zero-or-more future
 * auxiliary leases, all bound to one immutable logical presentation identity.
 */
struct PresentationResourceSet
{
  VideoPictureIdentity presentationIdentity;
  PresentationResourceLease primary;
  std::vector<PresentationResourceLease> auxiliaryResources;

  [[nodiscard]] static PresentationResourceSet SinglePrimary(const VideoPictureIdentity& identity,
                                                             const RenderFrameHandle& handle)
  {
    return {identity, PresentationResourceLease::Primary(handle), {}};
  }

  [[nodiscard]] bool IsSinglePrimary() const
  {
    return presentationIdentity.IsPresentationAdmissible() && primary.IsStructurallyValid() &&
           primary.role == PresentationResourceRole::PRIMARY && auxiliaryResources.empty();
  }

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!presentationIdentity.IsPresentationAdmissible() || !primary.IsStructurallyValid() ||
        primary.role != PresentationResourceRole::PRIMARY)
      return false;

    for (const auto& resource : auxiliaryResources)
    {
      if (!resource.IsStructurallyValid() || resource.role == PresentationResourceRole::PRIMARY)
        return false;

      for (const auto& other : auxiliaryResources)
      {
        if (&resource == &other)
          break;
        if (resource.auxiliaryIdentity == other.auxiliaryIdentity)
          return false;
      }
    }

    return true;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
