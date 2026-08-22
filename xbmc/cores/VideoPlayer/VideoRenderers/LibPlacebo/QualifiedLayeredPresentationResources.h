/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "PresentationResources.h"
#include "cores/VideoPlayer/QualifiedLayeredSourceInputs.h"

#include <optional>
#include <utility>

namespace KODI::VIDEO::LIBPLACEBO
{

enum class QualifiedLayeredPresentationResourcesStatus
{
  CREATED_PRIMARY_ONLY,
  CREATED_LAYERED,
  INVALID_SOURCE_INPUTS,
  STALE_TIMELINE,
  INVALID_PRESENTATION,
  MISSING_ENHANCEMENT_LEASE,
  UNEXPECTED_ENHANCEMENT_LEASE,
  ALLOCATION_FAILURE,
};

/*! \brief Non-executing binding of qualified source lifetimes to presentation leases.
 *
 * The source-input value retains the primary and enhancement decoded resources;
 * PresentationResourceSet names their future renderer lifetimes. This bridge
 * neither imports, reserves, submits, nor presents either resource.
 */
class QualifiedLayeredPresentationResources
{
public:
  struct CreateResult;

  [[nodiscard]] static CreateResult Create(
      KODI::VIDEO::QualifiedLayeredSourceInputs sourceInputs,
      const VideoPictureIdentity& presentationIdentity,
      const RenderFrameHandle& primaryHandle,
      std::optional<PresentationResourceLeaseIdentity> enhancementLease);

  [[nodiscard]] const KODI::VIDEO::QualifiedLayeredSourceInputs& SourceInputs() const noexcept
  {
    return m_sourceInputs;
  }
  [[nodiscard]] const PresentationResourceSet& Resources() const noexcept { return m_resources; }

private:
  QualifiedLayeredPresentationResources(KODI::VIDEO::QualifiedLayeredSourceInputs sourceInputs,
                                        PresentationResourceSet resources) noexcept
    : m_sourceInputs(std::move(sourceInputs)), m_resources(std::move(resources))
  {
  }

  KODI::VIDEO::QualifiedLayeredSourceInputs m_sourceInputs;
  PresentationResourceSet m_resources;
};

struct QualifiedLayeredPresentationResources::CreateResult
{
  QualifiedLayeredPresentationResourcesStatus status{
      QualifiedLayeredPresentationResourcesStatus::INVALID_SOURCE_INPUTS};
  std::optional<QualifiedLayeredPresentationResources> prepared;

  [[nodiscard]] bool IsCreated() const noexcept
  {
    return (status == QualifiedLayeredPresentationResourcesStatus::CREATED_PRIMARY_ONLY ||
            status == QualifiedLayeredPresentationResourcesStatus::CREATED_LAYERED) &&
           prepared.has_value();
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
