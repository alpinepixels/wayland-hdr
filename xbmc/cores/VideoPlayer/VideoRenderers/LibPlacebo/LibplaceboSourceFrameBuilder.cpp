/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "LibplaceboSourceFrameBuilder.h"

#include "LibplaceboTargetFrameBuilder.h"
#include "utils/VideoDiagnosticControl.h"
#include "utils/log.h"

#include <algorithm>

namespace KODI::VIDEO::LIBPLACEBO
{
namespace
{
LibplaceboFrameBuildStatus ToBuildStatus(LibplaceboSourceFrameDescriptionStatus status)
{
  switch (status)
  {
    case LibplaceboSourceFrameDescriptionStatus::SUCCESS:
      return LibplaceboFrameBuildStatus::SUCCESS;
    case LibplaceboSourceFrameDescriptionStatus::INVALID_SOURCE_COLOR:
      return LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR;
    case LibplaceboSourceFrameDescriptionStatus::INVALID_DYNAMIC_METADATA:
      return LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR;
    case LibplaceboSourceFrameDescriptionStatus::INVALID_DOLBY_VISION:
      return LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR;
    case LibplaceboSourceFrameDescriptionStatus::INVALID_CROP:
      return LibplaceboFrameBuildStatus::INVALID_CROP;
    case LibplaceboSourceFrameDescriptionStatus::INVALID_LAYOUT:
      return LibplaceboFrameBuildStatus::INVALID_LAYOUT;
  }
  return LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR;
}

bool PopulateLibplaceboFieldRealization(
    const RendererFieldRealizationIdentity& realization,
    pl_frame& frame)
{
  if (!realization.IsValid())
    return false;

  switch (realization.field)
  {
    case RendererFieldSelection::FULL:
      if (realization.pass != RendererFieldPass::FRAME)
        return false;

      frame.field = PL_FIELD_NONE;
      frame.first_field = PL_FIELD_NONE;
      frame.prev = nullptr;
      frame.next = nullptr;
      return true;

    case RendererFieldSelection::TOP:
      frame.field = PL_FIELD_TOP;
      break;

    case RendererFieldSelection::BOTTOM:
      frame.field = PL_FIELD_BOTTOM;
      break;
  }

  // A physical field without scheduler order is intentionally not enough
  // to authorize Bob. PresentSingle/Blend will be handled separately.
  if (realization.pass == RendererFieldPass::FRAME)
    return false;

  frame.first_field =
      realization.pass == RendererFieldPass::FIELD0
          ? frame.field
          : pl_field_other(frame.field);

  frame.prev = nullptr;
  frame.next = nullptr;
  return true;
}

bool HasExactPrimaryRequest(const LibplaceboImportedResourceBorrow& borrowed,
                            const KODI::VIDEO::VideoColorRenderRequest& request)
{
  const auto& identity = borrowed.PresentationIdentity();
  const bool sameIdentity = request.identity.epoch == identity.epoch &&
                            request.identity.sequence == identity.sequence &&
                            request.identity.timelineGeneration == identity.timelineGeneration;
  return borrowed.IsValid() && borrowed.Resource().role == PresentationResourceRole::PRIMARY &&
         sameIdentity && borrowed.Resource().primaryHandle &&
         request.handle == *borrowed.Resource().primaryHandle &&
         request.source.layout.kind == borrowed.Bundle().layout.sourceLayoutKind;
}

bool HasExactPrimaryRequest(
    const LibplaceboImportedResourceBorrow& borrowed,
    const KODI::VIDEO::DirectVideoExecutionAuthorization& authorization)
{
  const auto& identity = borrowed.PresentationIdentity();
  const bool sameIdentity = authorization.identity.epoch == identity.epoch &&
                            authorization.identity.sequence == identity.sequence &&
                            authorization.identity.timelineGeneration == identity.timelineGeneration;
  return borrowed.IsValid() && borrowed.Resource().role == PresentationResourceRole::PRIMARY &&
         sameIdentity && borrowed.Resource().primaryHandle &&
         authorization.handle == *borrowed.Resource().primaryHandle &&
         authorization.source.layout.kind == borrowed.Bundle().layout.sourceLayoutKind;
}

bool SamePresentationIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

bool HasValidPlaneTopology(const LibplaceboImportedResourceBundle& imported)
{
  if (!imported.HasValidPlanes() || !imported.layout.IsStructurallyValid() ||
      imported.planes.size() != imported.layout.planes.size() ||
      imported.planes.size() > PL_MAX_PLANES)
    return false;

  for (std::size_t index = 0; index < imported.planes.size(); ++index)
  {
    const auto& plane = imported.planes[index];
    const auto& layout = imported.layout.planes[index];
    if (plane.descriptor.planeIndex != index || layout.planeIndex != index ||
        plane.descriptor.width != layout.width || plane.descriptor.height != layout.height ||
        plane.texture == nullptr || plane.plane.texture != plane.texture ||
        plane.plane.components != layout.componentCount ||
        !std::equal(std::begin(plane.plane.component_mapping),
                    std::begin(plane.plane.component_mapping) + plane.plane.components,
                    layout.componentMapping.begin()))
      return false;
  }
  return true;
}

bool MatchesQualifiedImportedLayout(const KODI::VIDEO::VideoColorRenderRequest& request,
                                    const LibplaceboImportedResourceLayout& imported)
{
  if (!request.importedLayout.IsStructurallyValid() || !imported.IsStructurallyValid() ||
      request.importedLayout.importedTextureCount != imported.planes.size() ||
      request.importedLayout.libplaceboPlaneCount != imported.planes.size() ||
      request.importedLayout.packing.sampleDepth != imported.sampleDepth ||
      request.importedLayout.packing.storageDepth != imported.storageDepth ||
      request.importedLayout.packing.bitShift != imported.bitShift)
    return false;
  for (std::size_t index = 0; index < imported.planes.size(); ++index)
  {
    const auto& expected = request.importedLayout.planes[index];
    const auto& actual = imported.planes[index];
    const uint32_t minimumWidth =
        (imported.decodedWidth + (1U << expected.widthShift) - 1) >> expected.widthShift;
    const uint32_t minimumHeight =
        (imported.decodedHeight + (1U << expected.heightShift) - 1) >> expected.heightShift;
    if (expected.componentCount != actual.componentCount || actual.width < minimumWidth ||
        actual.height < minimumHeight)
      return false;
  }
  return true;
}
} // namespace

LibplaceboFrameBuildResult CLibplaceboSourceFrameBuilder::BuildPrimary(
    LibplaceboFrameBuildRequest request) const
{
  if ((request.execution == nullptr && request.colorRequest == nullptr) || !request.imported.IsValid())
    return {LibplaceboFrameBuildStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};

  const auto compatibilityExecution = request.colorRequest
                                          ? KODI::VIDEO::QualifiedVideoExecution::Process(
                                                *request.colorRequest)
                                          : KODI::VIDEO::QualifiedVideoExecution{};
  const auto& execution = request.execution ? *request.execution : compatibilityExecution;
  const auto* color = execution.ProcessRequest();
  const auto* direct = execution.DirectAuthorization();
  if (!execution.IsGenerationQualified())
    return {LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR, std::nullopt};
  const bool policyResidualFel = color && IsS084DolbyVisionFelProcessingAdmitted(*color);
  const bool mandatoryEnhancement =
      execution.resources.auxiliary.requirement ==
      KODI::VIDEO::QualifiedVideoResourceRequirement::REQUIRED;
  const bool diagnosticP7BlOnly =
      request.diagnosticP7BlOnly && color &&
      color->source.classification == KODI::VIDEO::VideoSourceClassification::DOLBY_VISION_PROFILE_7;
  const bool residualFel = mandatoryEnhancement && policyResidualFel && !diagnosticP7BlOnly;
  if (mandatoryEnhancement != policyResidualFel ||
      (mandatoryEnhancement && !request.enhancement) ||
      (!mandatoryEnhancement && request.enhancement && !diagnosticP7BlOnly))
  {
    if (mandatoryEnhancement || request.enhancement)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL source-frame rejected predicate=FEL_ATTACHMENT_ADMISSION "
          "mandatoryEnhancement={} enhancementBorrowPresent={} executionQualified={}",
          mandatoryEnhancement, request.enhancement.has_value(), execution.IsGenerationQualified());
    }
    return {LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR, std::nullopt};
  }
  const auto* executionIdentity = color ? &color->identity : direct ? &direct->identity : nullptr;
  if ((color == nullptr && direct == nullptr) ||
      (color && !HasExactPrimaryRequest(request.imported, *color)) ||
      (direct && !HasExactPrimaryRequest(request.imported, *direct)))
    return {executionIdentity &&
                    !SamePresentationIdentity(*executionIdentity,
                                              request.imported.PresentationIdentity())
                ? LibplaceboFrameBuildStatus::STALE_PRESENTATION
                : LibplaceboFrameBuildStatus::STALE_RESOURCE,
            std::nullopt};
  const auto& imported = request.imported.Bundle();
  if (!HasValidPlaneTopology(imported))
    return {LibplaceboFrameBuildStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};
  if (color && !MatchesQualifiedImportedLayout(*color, imported.layout))
    return {LibplaceboFrameBuildStatus::INVALID_LAYOUT, std::nullopt};

  pl_frame frame{};
  if (imported.importer == LibplaceboFrameImporterKind::VULKAN_FRAME)
  {
    if (!imported.mappedFrame ||
        imported.mappedFrame->num_planes != static_cast<int>(imported.planes.size()))
      return {LibplaceboFrameBuildStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};

    // pl_map_avframe_ex stores its opaque mapping state in user_data and uses
    // acquire/release to coordinate access to the borrowed Vulkan textures.
    // Keep the complete mapping contract; this transient frame remains
    // non-owning and the imported bundle borrow retains the sole mapped owner.
    frame = *imported.mappedFrame;
    for (std::size_t index = 0; index < imported.planes.size(); ++index)
    {
      if (frame.planes[index].texture != imported.planes[index].texture)
        return {LibplaceboFrameBuildStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};
    }
  }
  else
  {
    frame.num_planes = imported.planes.size();
    for (std::size_t index = 0; index < imported.planes.size(); ++index)
      frame.planes[index] = imported.planes[index].plane;
    frame.acquire = nullptr;
    frame.release = nullptr;
  }

  auto backing = std::make_unique<LibplaceboFrameDescriptionBacking>();
  const char* rejectionPredicate{};
  const auto description =
      color ? PopulateLibplaceboSourceFrameDescription(*color, imported.layout, frame,
                                                       &rejectionPredicate)
            : PopulateLibplaceboDirectSourceFrameDescription(*direct, imported.layout, frame,
                                                              &rejectionPredicate);
  if (description != LibplaceboSourceFrameDescriptionStatus::SUCCESS)
  {
    if (residualFel)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL source-frame rejected predicate=PRIMARY_DESCRIPTION status={} "
          "primaryValid={} primaryPlanes={} primarySystem={} primaryLevels={} "
          "primaries={} transfer={} hdrPresent={}",
          static_cast<int>(description), request.imported.IsValid(), frame.num_planes,
          static_cast<int>(frame.repr.sys), static_cast<int>(frame.repr.levels),
          static_cast<int>(frame.color.primaries), static_cast<int>(frame.color.transfer),
          color && color->source.staticMetadata.IsStructurallyValid());
    }
    return {ToBuildStatus(description), std::nullopt,
            rejectionPredicate ? rejectionPredicate : "SOURCE_DESCRIPTION_REJECTED"};
  }

  if (!PopulateLibplaceboFieldRealization(request.fieldRealization, frame))
    return {LibplaceboFrameBuildStatus::UNSUPPORTED_FIELD_REALIZATION,
            std::nullopt};

  if (color && !diagnosticP7BlOnly)
  {
    const auto dolbyVision = PopulateLibplaceboDolbyVisionDescription(*color, *backing, frame);
    if (dolbyVision != LibplaceboSourceFrameDescriptionStatus::SUCCESS)
    {
      if (residualFel)
      {
        KODI_VIDEO_DIAGNOSTIC_LOGF(
            LOGERROR,
            "PLAYBACK-FEL source-frame rejected predicate=DOVI_DESCRIPTION status={} "
            "doviBefore={} doviAfter={} nlqActive={}",
            static_cast<int>(dolbyVision), false, frame.repr.dovi != nullptr,
            frame.repr.dovi && frame.repr.dovi->nlq_active);
      }
      return {ToBuildStatus(dolbyVision), std::nullopt};
    }
  }

  std::optional<LibplaceboPreparedFrame> enhancement;
  if (residualFel)
  {
#if PL_API_VER >= 367 && defined(PL_HAVE_DOVI)
    auto enhancementBorrow = std::move(*request.enhancement);
    const bool enhancementValid = enhancementBorrow.IsValid();
    const bool enhancementRole =
        enhancementValid && enhancementBorrow.Resource().role == PresentationResourceRole::ENHANCEMENT_LAYER;
    const bool exactPresentation =
        enhancementValid && SamePresentationIdentity(enhancementBorrow.PresentationIdentity(), color->identity);
    const bool validPlaneTopology = enhancementValid && HasValidPlaneTopology(enhancementBorrow.Bundle());
    if (!enhancementValid || !enhancementRole || !exactPresentation || !validPlaneTopology)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL source-frame rejected predicate=ENHANCEMENT_ATTACHMENT_ELIGIBILITY "
          "enhancementValid={} role={} exactPresentation={} validPlaneTopology={} "
          "enhancementPlanes={} enhancementIdentity={}:{}:{} primaryIdentity={}:{}:{}",
          enhancementValid, enhancementRole, exactPresentation, validPlaneTopology,
          enhancementValid ? enhancementBorrow.Bundle().planes.size() : 0,
          enhancementValid ? enhancementBorrow.PresentationIdentity().epoch : 0,
          enhancementValid ? enhancementBorrow.PresentationIdentity().sequence : 0,
          enhancementValid ? enhancementBorrow.PresentationIdentity().timelineGeneration : 0,
          color->identity.epoch, color->identity.sequence, color->identity.timelineGeneration);
      return {LibplaceboFrameBuildStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};
    }

    const auto& importedEnhancement = enhancementBorrow.Bundle();
    pl_frame enhancementFrame{};
    if (importedEnhancement.importer == LibplaceboFrameImporterKind::VULKAN_FRAME)
    {
      const auto& mapped = importedEnhancement.mappedFrame;
      if (!mapped || !mapped->acquire || !mapped->release || !mapped->user_data ||
          mapped->num_planes != static_cast<int>(importedEnhancement.planes.size()))
        return {LibplaceboFrameBuildStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};

      // The contributor borrow keeps the original mapping alive. libplacebo
      // independently acquires and releases this non-owning EL frame copy.
      enhancementFrame = *mapped;
      for (std::size_t index = 0; index < importedEnhancement.planes.size(); ++index)
      {
        if (enhancementFrame.planes[index].texture != importedEnhancement.planes[index].texture)
          return {LibplaceboFrameBuildStatus::INVALID_IMPORTED_RESOURCE, std::nullopt};
      }
    }
    else
    {
      enhancementFrame.num_planes = importedEnhancement.planes.size();
      for (std::size_t index = 0; index < importedEnhancement.planes.size(); ++index)
        enhancementFrame.planes[index] = importedEnhancement.planes[index].plane;
    }
    if (PopulateLibplaceboEnhancementLayerDescription(importedEnhancement.layout,
                                                       enhancementFrame) !=
        LibplaceboSourceFrameDescriptionStatus::SUCCESS)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGERROR,
          "PLAYBACK-FEL source-frame rejected predicate=ENHANCEMENT_DESCRIPTION "
          "enhancementPlanes={} layoutValid={}",
          enhancementFrame.num_planes, importedEnhancement.layout.IsStructurallyValid());
      return {LibplaceboFrameBuildStatus::INVALID_LAYOUT, std::nullopt};
    }

    enhancement = LibplaceboPreparedFrame{std::move(enhancementBorrow),
                                           std::make_unique<LibplaceboFrameDescriptionBacking>(),
                                           enhancementFrame};
#else
    return {LibplaceboFrameBuildStatus::INVALID_SOURCE_COLOR, std::nullopt};
#endif
  }

  LibplaceboPreparedFrame prepared{std::move(request.imported), std::move(backing), frame};
  LibplaceboPreparedPresentation presentation{color ? color->identity : direct->identity,
                                               std::move(prepared), std::move(enhancement)};
  if (residualFel)
  {
    const auto& primaryFrame = presentation.Frames().front().Frame();
    const bool enhancementAttached = presentation.Frames().size() == 2 &&
                                     primaryFrame.enhancement_layer ==
                                         &presentation.Frames().back().Frame();
    KODI_VIDEO_DIAGNOSTIC_LOGF(
        LOGDEBUG,
        "PLAYBACK-FEL source-frame qualified primaryValid={} primaryPlanes={} "
        "enhancementValid={} enhancementPlanes={} dovi={} nlq={} enhancementAttached={} "
        "executionGenerationValid={} presentationAuthorityValid={}",
        presentation.Frames().front().Imported().IsStructurallyValid(), primaryFrame.num_planes,
        presentation.Frames().size() == 2,
        presentation.Frames().size() == 2 ? presentation.Frames().back().Frame().num_planes : 0,
        primaryFrame.repr.dovi != nullptr,
        primaryFrame.repr.dovi && primaryFrame.repr.dovi->nlq_active, enhancementAttached,
        execution.IsGenerationQualified(),
        SamePresentationIdentity(presentation.Identity(),
                                 color ? color->identity : direct->identity));
  }
  else
  {
    const auto& primaryFrame = presentation.Frames().front().Frame();
    if (diagnosticP7BlOnly)
    {
      KODI_VIDEO_DIAGNOSTIC_LOGF(
          LOGDEBUG,
          "PLAYBACK-P7 bl-only-frame identity={}:{}:{} dovi=false enhancement=false "
          "transfer={} primaries={} policyResidualFel={}",
          presentation.Identity().epoch, presentation.Identity().sequence,
          presentation.Identity().timelineGeneration,
          primaryFrame.color.transfer == PL_COLOR_TRC_PQ ? "PQ" : "OTHER",
          primaryFrame.color.primaries == PL_COLOR_PRIM_BT_2020 ? "BT2020" : "OTHER",
          policyResidualFel);
    }
  }
  return {LibplaceboFrameBuildStatus::SUCCESS, std::move(presentation)};
}

} // namespace KODI::VIDEO::LIBPLACEBO
