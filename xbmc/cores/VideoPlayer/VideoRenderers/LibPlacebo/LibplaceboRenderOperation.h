/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboExecutionDomain.h"
#include "LibplaceboImportedResource.h"
#include "LibplaceboOperation.h"
#include "LibplaceboRenderTarget.h"
#include "RendererCompletion.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"

#include <optional>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

/*!\brief Backend-neutral input to one future libplacebo render operation. */
struct LibplaceboRenderRequest
{
  VideoPictureIdentity presentationIdentity;
  RendererWorkIdentity work;
  std::vector<const LibplaceboImportedResourceBundle*> importedResources;
  LibplaceboRenderTargetIdentity target;
  RenderTargetContentIdentity content;
  LibplaceboExecutionDomain executionDomain;
  const KODI::VIDEO::VideoColorRenderRequest* qualifiedColor{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!presentationIdentity.IsPresentationAdmissible() || !work.IsValid() || !target.IsValid() ||
        !content.IsValid() || content.target != target || content.renderedWork != work ||
        !executionDomain.IsValid() || qualifiedColor == nullptr || importedResources.empty())
      return false;

    bool containsWorkResource{false};
    for (const auto* resource : importedResources)
    {
      if (resource == nullptr || !resource->IsStructurallyValid() ||
          resource->executionContext != target.executionContext)
        return false;
      containsWorkResource = containsWorkResource || resource->resource == work.resource;
    }
    return containsWorkResource;
  }
};

/*!\brief Typed outcome for one exact render operation. */
struct LibplaceboRenderResult
{
  RendererWorkIdentity work;
  LibplaceboOperationStatus status{LibplaceboOperationStatus::BACKEND_ERROR};
  std::optional<RendererCompletionToken> completion;
};

/*!
 * Call-scoped render material. The pl_frame values are non-owning transient
 * descriptions held by S04/S06 guards; their texture owners remain below the
 * imported-resource and target boundaries.
 */
struct LibplaceboRenderExecutionRequest
{
  LibplaceboRenderRequest authority;
  const pl_frame* sourceFrame{};
  const pl_frame* targetFrame{};
  const pl_render_params* renderParams{};
  LibplaceboBackendExecutionLease executionLease;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return authority.IsStructurallyValid() && sourceFrame != nullptr && targetFrame != nullptr &&
           renderParams != nullptr &&
           executionLease.IsAccepted() &&
           executionLease.executionContext == authority.target.executionContext &&
           executionLease.executionDomain == authority.executionDomain;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
