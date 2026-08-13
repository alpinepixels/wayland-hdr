/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "LibplaceboImportedResource.h"
#include "LibplaceboExecutionDomain.h"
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
  LibplaceboExecutionDomain executionDomain;
  const KODI::VIDEO::VideoColorRenderRequest* qualifiedColor{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!presentationIdentity.IsPresentationAdmissible() || !work.IsValid() || !target.IsValid() ||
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

} // namespace KODI::VIDEO::LIBPLACEBO
