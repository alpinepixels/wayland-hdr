/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#pragma once

#include "cores/VideoPlayer/VideoDecodedImageDescription.h"

#include "ExternalImageDescriptor.h"
#include "GraphicsExecutionContext.h"
#include "LibplaceboResourceIdentity.h"
#include "PresentationResources.h"
#include "cores/VideoPlayer/VideoColorState.h"
#include "cores/VideoPlayer/VideoColorRenderRequest.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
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
  VULKAN_FRAME,
};

enum class LibplaceboImportedResourceRetirementObligation
{
  NONE,
  IMPORTER_RELEASE_REQUIRED,
};

/*!
 * \brief Allocation identity for one software source-plane texture.
 *
 * pl_upload_plane() recreates when any of these requested texture parameters
 * is not covered by the supplied allocation. The software importer always
 * requests sampleable and host-writable textures, with blit_src determined by
 * the selected format's capabilities; those usage requirements are invariant
 * for this upload path and therefore do not need to be duplicated in the key.
 * pl_upload_plane() remains the final compatibility authority.
 */
struct SoftwareTextureCompatibilityKey
{
  int width{};
  int height{};
  pl_fmt format{};

  [[nodiscard]] bool operator==(const SoftwareTextureCompatibilityKey& other) const
  {
    return width == other.width && height == other.height && format == other.format;
  }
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
 * One libplacebo-visible texture and its plane view.
 *
 * Ownership is importer-specific. SOFTWARE and EXTERNAL_IMAGE importers own
 * independently retired textures. VULKAN_FRAME planes are borrowed views into
 * one mapped pl_frame and must never be destroyed individually.
 */
struct LibplaceboImportedPlane
{
  LibplaceboImportedPlane() = default;
  LibplaceboImportedPlane(LibplaceboImportedImageDescriptor descriptor_,
                         pl_plane plane_,
                         pl_tex texture_,
                         std::optional<SoftwareTextureCompatibilityKey> softwareTextureKey_ = {})
    : descriptor(descriptor_),
      plane(plane_),
      texture(texture_),
      softwareTextureKey(std::move(softwareTextureKey_))
  {
  }

  LibplaceboImportedImageDescriptor descriptor;
  pl_plane plane{};
  pl_tex texture{};
  std::optional<SoftwareTextureCompatibilityKey> softwareTextureKey;
};

/*!
 * \brief GPU-only sources retained until the imported resource is physically
 * retired. These are not pl_frame planes and are never exposed to shaders.
 */
/*!
 * Immutable source-layout evidence recorded by an importer when it creates
 * the textures. It describes source representation, not output policy and
 * never owns a texture or source buffer.
 */
struct LibplaceboImportedPlaneLayout
{
  uint32_t planeIndex{};
  uint32_t width{};
  uint32_t height{};
  uint8_t componentCount{};
  std::array<int, 4> componentMapping{};

  [[nodiscard]] bool IsStructurallyValid() const
  {
    return width != 0 && height != 0 && componentCount != 0 && componentCount <= 4;
  }
};

/*!\brief Immutable external-memory evidence for one imported source plane. */
struct LibplaceboExternalImagePlaneLayout
{
  ExternalImageFormat drmFormat;
  uint32_t objectIndex{};
  uint64_t objectSize{};
  ExternalImageModifier modifier;
  uint64_t offset{};
  uint64_t stride{};

  [[nodiscard]] bool IsStructurallyValid(std::size_t objectCount) const
  {
    return drmFormat.IsValid() && objectIndex < objectCount && objectSize != 0 &&
           modifier.IsValid() && stride != 0;
  }
};

/*!\brief Immutable external layout fingerprint paired with an imported bundle. */
struct LibplaceboExternalImageLayout
{
  uint32_t objectCount{};
  std::vector<LibplaceboExternalImagePlaneLayout> planes;

  [[nodiscard]] bool IsStructurallyValid(std::size_t importedPlaneCount) const
  {
    if (objectCount == 0 || planes.size() != importedPlaneCount)
      return false;
    for (const auto& plane : planes)
    {
      if (!plane.IsStructurallyValid(objectCount))
        return false;
    }
    return true;
  }
};

struct LibplaceboImportedResourceLayout
{
  KODI::VIDEO::VideoSourceLayoutKind sourceLayoutKind{KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN};
  uint32_t decodedWidth{};
  uint32_t decodedHeight{};
  uint8_t sampleDepth{};
  uint8_t storageDepth{};
  uint8_t bitShift{};
  std::vector<LibplaceboImportedPlaneLayout> planes;

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (sourceLayoutKind == KODI::VIDEO::VideoSourceLayoutKind::UNKNOWN || decodedWidth == 0 ||
        decodedHeight == 0 || sampleDepth == 0 || storageDepth < sampleDepth || planes.empty() ||
        planes.size() > PL_MAX_PLANES)
      return false;

    for (std::size_t index = 0; index < planes.size(); ++index)
    {
      if (!planes[index].IsStructurallyValid() || planes[index].planeIndex != index)
        return false;
    }
    return true;
  }
};

// Convert the completed libplacebo import's physical plane realization into
// the qualified request's renderer-facing layout evidence. This deliberately
// derives only from the imported layout, never from AVPixelFormat or another
// source-semantic table.
inline std::optional<KODI::VIDEO::VideoColorImportedLayout>
ToQualifiedImportedLayout(const LibplaceboImportedResourceLayout& layout,
                          const char** rejectionPredicate = nullptr)
{
  const auto reject = [rejectionPredicate](const char* predicate)
  {
    if (rejectionPredicate)
      *rejectionPredicate = predicate;
    return std::optional<KODI::VIDEO::VideoColorImportedLayout>{};
  };
  if (!layout.IsStructurallyValid()) return reject("IMPORTED_LAYOUT_NOT_STRUCTURALLY_VALID");
  if (layout.planes.size() > 3) return reject("IMPORTED_PLANE_COUNT_EXCEEDS_3");

  if (rejectionPredicate)
    *rejectionPredicate = nullptr;

  KODI::VIDEO::VideoColorImportedLayout result;
  result.importedTextureCount = static_cast<uint8_t>(layout.planes.size());
  result.libplaceboPlaneCount = result.importedTextureCount;
  // A non-zero shift is uniquely MSB-aligned under VideoStoragePacking's
  // invariant; zero shift is the canonical LSB-aligned representation.
  const auto alignment =
      layout.bitShift == 0 ? KODI::VIDEO::VideoSamplePacking::LSB_ALIGNED
                           : KODI::VIDEO::VideoSamplePacking::MSB_ALIGNED;
  result.packing = {layout.sampleDepth, layout.storageDepth, layout.bitShift, alignment};

  for (std::size_t index = 0; index < layout.planes.size(); ++index)
  {
    const auto& plane = layout.planes[index];
    if (plane.width == 0 || plane.height == 0)
      return reject("IMPORTED_PLANE_EXTENT_ZERO");

    std::optional<uint8_t> widthShift;
    std::optional<uint8_t> heightShift;
    for (uint8_t shift = 0; shift <= 2; ++shift)
    {
      if (plane.width == ((layout.decodedWidth + (1U << shift) - 1U) >> shift))
        widthShift = shift;
      if (plane.height == ((layout.decodedHeight + (1U << shift) - 1U) >> shift))
        heightShift = shift;
    }
    if (!widthShift || !heightShift)
      return reject("IMPORTED_PLANE_EXTENT_NOT_COVERED_BY_DECODED_EXTENT");
    result.planes[index] = {plane.componentCount, *widthShift, *heightShift};
  }

  if (!result.IsStructurallyValid())
    return reject("QUALIFIED_IMPORTED_LAYOUT_RESULT_INVALID");
  return result;
}

/*!
 * \brief Translate one canonical decoded-image component semantic to libplacebo.
 *
 * This is a renderer-adapter operation only. It performs no backend capability
 * discovery and does not alter canonical decoded-image or transport facts.
 */

inline int LibplaceboChannelForSourceSemantic(
    KODI::VIDEO::VideoSourceComponentSemantic semantic)
{
  switch (semantic)
  {
    case KODI::VIDEO::VideoSourceComponentSemantic::LUMA:
      return PL_CHANNEL_Y;

    case KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_BLUE:
      return PL_CHANNEL_CB;

    case KODI::VIDEO::VideoSourceComponentSemantic::CHROMA_RED:
      return PL_CHANNEL_CR;

    case KODI::VIDEO::VideoSourceComponentSemantic::RED:
      return PL_CHANNEL_R;

    case KODI::VIDEO::VideoSourceComponentSemantic::GREEN:
      return PL_CHANNEL_G;

    case KODI::VIDEO::VideoSourceComponentSemantic::BLUE:
      return PL_CHANNEL_B;

    case KODI::VIDEO::VideoSourceComponentSemantic::ALPHA:
      return PL_CHANNEL_A;

    default:
      return PL_CHANNEL_NONE;
  }
}

/*!
 * \brief Build renderer-facing libplacebo plane semantics from a decoded image.
 *
 * The returned layout is realization input/evidence, not source authority.
 * Physical format, modifier and device capability remain backend queries.
 */
inline std::optional<LibplaceboImportedResourceLayout>
DescribeLibplaceboImportedResourceLayout(
    const KODI::VIDEO::VideoDecodedImageDescription& decodedImage)
{
  if (!decodedImage.IsStructurallyValid())
    return std::nullopt;

  LibplaceboImportedResourceLayout layout;

  layout.sourceLayoutKind =
      decodedImage.sourceLayoutKind;

  layout.decodedWidth =
      decodedImage.decodedWidth;

  layout.decodedHeight =
      decodedImage.decodedHeight;

  layout.sampleDepth =
      decodedImage.packing.sampleDepth;

  layout.storageDepth =
      decodedImage.packing.storageDepth;

  layout.bitShift =
      decodedImage.packing.bitShift;

  layout.planes.reserve(
      decodedImage.planes.size());

  for (const auto& decodedPlane :
       decodedImage.planes)
  {
    LibplaceboImportedPlaneLayout plane;

    plane.planeIndex =
        decodedPlane.planeIndex;

    plane.width =
        decodedPlane.width;

    plane.height =
        decodedPlane.height;

    plane.componentCount =
        decodedPlane.componentCount;

    plane.componentMapping.fill(
        PL_CHANNEL_NONE);

    for (uint8_t component = 0;
         component < decodedPlane.componentCount;
         ++component)
    {
      const int channel =
          LibplaceboChannelForSourceSemantic(
              decodedPlane
                  .components[component]
                  .semantic);

      if (channel == PL_CHANNEL_NONE)
        return std::nullopt;

      plane.componentMapping[component] =
          channel;
    }

    if (!plane.IsStructurallyValid())
      return std::nullopt;

    layout.planes.push_back(
        std::move(plane));
  }

  if (!layout.IsStructurallyValid())
    return std::nullopt;

  return layout;
}


/*!
 * \brief Reconcile external transport topology with canonical decoded-image topology.
 *
 * This checks only facts shared by both contracts: structural validity, exported
 * extent coverage, plane count and ordered plane identity. Physical format,
 * modifier and device capability are deliberately qualified by the backend.
 */
inline bool IsLibplaceboExternalImageTopologyCompatible(
    const ExternalImageDescriptor& descriptor,
    const KODI::VIDEO::VideoDecodedImageDescription& decodedImage)
{
  if (!descriptor.IsStructurallyValid() ||
      !decodedImage.IsStructurallyValid() ||
      descriptor.width < decodedImage.decodedWidth ||
      descriptor.height < decodedImage.decodedHeight ||
      descriptor.layers.size() != decodedImage.planes.size())
  {
    return false;
  }

  for (std::size_t index = 0;
       index < descriptor.layers.size();
       ++index)
  {
    const auto& layer =
        descriptor.layers[index];

    const auto& decodedPlane =
        decodedImage.planes[index];

    if (layer.planeIndex !=
        decodedPlane.planeIndex)
    {
      return false;
    }
  }

  return true;
}

/*!
 * \brief Build libplacebo image inventory from qualified realization layout.
 *
 * The plane count and geometry are consumed, not re-derived from format names.
 * Canonical decoded-image semantics are defined upstream.
 */
inline std::vector<LibplaceboImportedImageDescriptor>
DescribeLibplaceboImportedImages(
    const LibplaceboImportedResourceLayout& layout)
{
  std::vector<LibplaceboImportedImageDescriptor> images;

  if (!layout.IsStructurallyValid())
    return images;

  images.reserve(layout.planes.size());

  for (const auto& plane : layout.planes)
  {
    images.push_back(
        {plane.planeIndex,
         plane.width,
         plane.height});
  }

  return images;
}


/*! \brief Immutable, diagnostic-only host upload facts for one software plane.
 *
 * These values describe the upload call which has already completed on the
 * CPU. They never own, retain, or later dereference the FFmpeg source pointer.
 * They are populated only by the opt-in GPU-stage fence diagnostic.
 */
struct LibplaceboSoftwareUploadPlaneDiagnostic
{
  uintptr_t sourcePointer{};
  uintptr_t normalizedPointer{};
  int originalRowStride{};
  uint64_t normalizedRowStride{};
  uint32_t width{};
  uint32_t height{};
  uint64_t minimumRowBytes{};
  uint8_t componentSize{};
  std::string formatName;
};

struct LibplaceboSoftwareUploadDiagnostics
{
  std::vector<LibplaceboSoftwareUploadPlaneDiagnostic> planes;

  [[nodiscard]] bool IsStructurallyValid() const { return !planes.empty(); }
};

/*!\brief Typed producer-storage lifetime retained beneath an imported bundle.
 *
 * This intentionally owns no pl_tex and exposes no producer/platform object.
 * A producer-specific implementation may retain the decoded-resource reference
 * required to keep its source storage valid until this lifetime is released.
 */
class IImportedSourceLifetime
{
public:
  virtual ~IImportedSourceLifetime() = default;
};

/*!\brief Imported representation of one contributing resource lifetime.
 *
 * S03 records libplacebo-visible resources beneath the exact resource lease
 * and execution context. Ownership is importer-specific: conventional
 * importers own independent textures, while VULKAN_FRAME retains one mapped
 * pl_frame whose exposed planes are borrowed views.
 *
 * Destruction remains an explicit importer operation. This move-only value
 * type never destroys a texture or unmaps a mapped AVFrame implicitly.
 */
class LibplaceboImportedResourceBundle
{
public:
  LibplaceboImportedResourceBundle() = default;
  LibplaceboImportedResourceBundle(LibplaceboResourceIdentity resource,
                                   GraphicsExecutionContextIdentity executionContext,
                                   LibplaceboFrameImporterKind importer,
                                   std::vector<LibplaceboImportedImageDescriptor> images,
                                   LibplaceboImportedResourceRetirementObligation retirement,
                                   LibplaceboImportedResourceLayout layout = {},
                                   std::optional<LibplaceboExternalImageLayout> externalLayout = std::nullopt,
                                   std::unique_ptr<IImportedSourceLifetime> sourceLifetime = {},
                                   std::optional<LibplaceboSoftwareUploadDiagnostics>
                                       softwareUploadDiagnostics = std::nullopt)
    : resource(std::move(resource)),
      executionContext(executionContext),
      importer(importer),
      images(std::move(images)),
      retirement(retirement),
      layout(std::move(layout)),
      externalLayout(std::move(externalLayout)),
      sourceLifetime(std::move(sourceLifetime)),
      softwareUploadDiagnostics(std::move(softwareUploadDiagnostics))
  {
  }

  LibplaceboImportedResourceBundle(const LibplaceboImportedResourceBundle&) = delete;
  LibplaceboImportedResourceBundle& operator=(const LibplaceboImportedResourceBundle&) = delete;
  LibplaceboImportedResourceBundle(LibplaceboImportedResourceBundle&&) noexcept = default;
  LibplaceboImportedResourceBundle& operator=(LibplaceboImportedResourceBundle&&) noexcept = delete;
  ~LibplaceboImportedResourceBundle() = default;

  LibplaceboResourceIdentity resource;
  GraphicsExecutionContextIdentity executionContext;
  LibplaceboFrameImporterKind importer{LibplaceboFrameImporterKind::UNKNOWN};
  std::vector<LibplaceboImportedImageDescriptor> images;
  std::vector<LibplaceboImportedPlane> planes;

  // Optional owner of one libplacebo AVFrame mapping.
  //
  // VULKAN_FRAME uses this to retain the one pl_map_avframe_ex() mapping
  // beneath all borrowed plane views. The bundle destructor deliberately does
  // not unmap it: GPU retirement remains an explicit importer operation.
  std::unique_ptr<pl_frame> mappedFrame;

  LibplaceboImportedResourceRetirementObligation retirement{
      LibplaceboImportedResourceRetirementObligation::NONE};
  // Set exactly once by the importer before publication. The builder treats
  // this as immutable evidence rather than re-deriving packing from a later
  // texture or request.
  const LibplaceboImportedResourceLayout layout;
  // Empty for S03 software uploads. When set, this is immutable external
  // storage evidence parallel to the source layout, not a texture owner.
  const std::optional<LibplaceboExternalImageLayout> externalLayout;
  // Optional producer-storage pin. It stays with the imported bundle, never a
  // transient source pl_frame, and is released only with bundle retirement.
  std::unique_ptr<IImportedSourceLifetime> sourceLifetime;
  // Optional immutable observation values. This intentionally contains no
  // resource reference and has no role in import, execution or retirement.
  const std::optional<LibplaceboSoftwareUploadDiagnostics> softwareUploadDiagnostics;

  [[nodiscard]] bool HasImportedSourceLifetime() const { return sourceLifetime != nullptr; }

  [[nodiscard]] bool IsStructurallyValid() const
  {
    if (!resource.IsStructurallyValid() || !executionContext.IsValid() ||
        importer == LibplaceboFrameImporterKind::UNKNOWN)
      return false;

    if (resource.preparation &&
        (resource.preparation->executionContext != executionContext ||
         !resource.preparation->IsValid()))
      return false;

    if (externalLayout && !externalLayout->IsStructurallyValid(images.size()))
      return false;

    for (const auto& image : images)
    {
      if (!image.IsStructurallyValid())
        return false;
    }
    return true;
  }

  [[nodiscard]] bool HasValidPlanes() const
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
