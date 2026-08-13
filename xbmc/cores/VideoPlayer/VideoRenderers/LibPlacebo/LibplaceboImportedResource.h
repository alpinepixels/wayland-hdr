/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "GraphicsExecutionContext.h"
#include "PresentationResources.h"

#include <cstdint>
#include <utility>
#include <vector>

#include <libplacebo/renderer.h>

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

/*!
 * One owned libplacebo texture and its non-owning plane view. The texture is
 * destroyed only by the importer through an exact live backend snapshot.
 */
struct LibplaceboImportedPlane
{
  LibplaceboImportedImageDescriptor descriptor;
  pl_plane plane{};
  pl_tex texture{};
};

/*!\brief Imported representation of one contributing resource lifetime.
 *
 * S03 records the owned libplacebo textures beneath the exact resource lease
 * and execution context. Destruction remains an explicit importer operation;
 * this move-only value type never destroys a texture implicitly.
 */
class LibplaceboImportedResourceBundle
{
public:
  LibplaceboImportedResourceBundle() = default;
  LibplaceboImportedResourceBundle(PresentationResourceLease resource,
                                   GraphicsExecutionContextIdentity executionContext,
                                   LibplaceboFrameImporterKind importer,
                                   std::vector<LibplaceboImportedImageDescriptor> images,
                                   LibplaceboImportedResourceRetirementObligation retirement)
    : resource(std::move(resource)),
      executionContext(executionContext),
      importer(importer),
      images(std::move(images)),
      retirement(retirement)
  {
  }

  LibplaceboImportedResourceBundle(const LibplaceboImportedResourceBundle&) = delete;
  LibplaceboImportedResourceBundle& operator=(const LibplaceboImportedResourceBundle&) = delete;
  LibplaceboImportedResourceBundle(LibplaceboImportedResourceBundle&&) noexcept = default;
  LibplaceboImportedResourceBundle& operator=(LibplaceboImportedResourceBundle&&) noexcept = default;
  ~LibplaceboImportedResourceBundle() = default;

  PresentationResourceLease resource;
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboFrameImporterKind importer{LibplaceboFrameImporterKind::UNKNOWN};
  std::vector<LibplaceboImportedImageDescriptor> images;
  std::vector<LibplaceboImportedPlane> planes;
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

  [[nodiscard]] bool HasOwnedPlanes() const
  {
    if (planes.empty() || planes.size() != images.size())
      return false;
    for (const auto& importedPlane : planes)
    {
      if (!importedPlane.descriptor.IsStructurallyValid() || importedPlane.texture == nullptr ||
          importedPlane.plane.texture != importedPlane.texture)
        return false;
    }
    return true;
  }
};

} // namespace KODI::VIDEO::LIBPLACEBO
