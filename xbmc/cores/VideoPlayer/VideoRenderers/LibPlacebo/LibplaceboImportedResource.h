/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "PresentationResources.h"

#include <cstdint>
#include <vector>

namespace KODI::VIDEO::LIBPLACEBO
{

enum class LibplaceboFrameImporterKind
{
  UNKNOWN,
  SOFTWARE,
  VAAPI,
  EXTERNAL_IMAGE,
};

enum class LibplaceboImportedResourceRetirementObligation
{
  NONE,
  IMPORTER_RELEASE_REQUIRED,
};

/*!\brief One libplacebo-visible image/plane entry without a backend object. */
struct LibplaceboImportedImageDescriptor
{
  uint32_t planeIndex{};
  uint32_t width{};
  uint32_t height{};

  [[nodiscard]] bool IsStructurallyValid() const { return width != 0 && height != 0; }
};

/*!\brief Imported representation of one contributing resource lifetime.
 *
 * S02.1A deliberately records no pl_tex or external handle ownership. S03
 * will attach those backend/importer facts under this exact lease and context.
 */
struct LibplaceboImportedResourceBundle
{
  PresentationResourceLease resource;
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboFrameImporterKind importer{LibplaceboFrameImporterKind::UNKNOWN};
  std::vector<LibplaceboImportedImageDescriptor> images;
  LibplaceboImportedResourceRetirementObligation retirement{
      LibplaceboImportedResourceRetirementObligation::NONE};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!resource.IsStructurallyValid() || !executionContext.IsValid() ||
        importer == LibplaceboFrameImporterKind::UNKNOWN)
      return false;

    for (const auto& image : images)
    {
      if (!image.IsStructurallyValid())
        return false;
    }
    return true;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
