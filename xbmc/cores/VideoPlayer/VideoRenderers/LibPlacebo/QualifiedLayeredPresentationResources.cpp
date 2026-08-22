/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "QualifiedLayeredPresentationResources.h"

#include <new>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{

QualifiedLayeredPresentationResources::CreateResult QualifiedLayeredPresentationResources::Create(
    KODI::VIDEO::QualifiedLayeredSourceInputs sourceInputs,
    const VideoPictureIdentity& presentationIdentity,
    const RenderFrameHandle& primaryHandle,
    std::optional<PresentationResourceLeaseIdentity> enhancementLease)
{
  if (!sourceInputs.IsStructurallyValid())
    return {QualifiedLayeredPresentationResourcesStatus::INVALID_SOURCE_INPUTS, std::nullopt};
  if (presentationIdentity.timelineGeneration != sourceInputs.PrimaryIdentity().timelineGeneration)
    return {QualifiedLayeredPresentationResourcesStatus::STALE_TIMELINE, std::nullopt};
  if (!presentationIdentity.IsPresentationAdmissible() || !primaryHandle.HasGeneration() ||
      primaryHandle.index < 0)
  {
    return {QualifiedLayeredPresentationResourcesStatus::INVALID_PRESENTATION, std::nullopt};
  }
  if (sourceInputs.HasEnhancement() != enhancementLease.has_value())
  {
    return {sourceInputs.HasEnhancement()
                ? QualifiedLayeredPresentationResourcesStatus::MISSING_ENHANCEMENT_LEASE
                : QualifiedLayeredPresentationResourcesStatus::UNEXPECTED_ENHANCEMENT_LEASE,
            std::nullopt};
  }

  PresentationResourceSet resources =
      PresentationResourceSet::SinglePrimary(presentationIdentity, primaryHandle);
  if (enhancementLease)
  {
    if (!enhancementLease->IsValid())
      return {QualifiedLayeredPresentationResourcesStatus::MISSING_ENHANCEMENT_LEASE,
              std::nullopt};
    resources.auxiliaryResources.push_back(
        {PresentationResourceRole::ENHANCEMENT_LAYER, std::nullopt, enhancementLease});
  }
  if (!resources.IsStructurallyValid())
    return {QualifiedLayeredPresentationResourcesStatus::INVALID_PRESENTATION, std::nullopt};

  try
  {
    const auto status = sourceInputs.HasEnhancement()
                            ? QualifiedLayeredPresentationResourcesStatus::CREATED_LAYERED
                            : QualifiedLayeredPresentationResourcesStatus::CREATED_PRIMARY_ONLY;
    return {status, QualifiedLayeredPresentationResources{std::move(sourceInputs),
                                                           std::move(resources)}};
  }
  catch (const std::bad_alloc&)
  {
    return {QualifiedLayeredPresentationResourcesStatus::ALLOCATION_FAILURE, std::nullopt};
  }
}

} // namespace KODI::VIDEO::LIBPLACEBO
