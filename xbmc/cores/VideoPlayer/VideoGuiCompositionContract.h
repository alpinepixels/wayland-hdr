/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "GuiCompositionAlphaBlend.h"
#include "GuiCompositionReferenceWhite.h"
#include "VideoOutputCoordinator.h"

#include <optional>

namespace KODI::VIDEO
{

struct VideoOutputContractBuildResult;

enum class VideoGuiCompositionLayerPresence
{
  UNKNOWN,
  ABSENT,
  PRESENT,
};

struct VideoGuiCompositionParticipants
{
  VideoGuiCompositionLayerPresence video{VideoGuiCompositionLayerPresence::UNKNOWN};
  VideoGuiCompositionLayerPresence gui{VideoGuiCompositionLayerPresence::UNKNOWN};

  [[nodiscard]] constexpr bool IsStructurallyValid() const
  {
    return video != VideoGuiCompositionLayerPresence::UNKNOWN &&
           gui != VideoGuiCompositionLayerPresence::UNKNOWN &&
           (video == VideoGuiCompositionLayerPresence::PRESENT ||
            gui == VideoGuiCompositionLayerPresence::PRESENT);
  }
};

enum class VideoCompositionAlphaDisposition
{
  UNKNOWN,
  OPAQUE_BASE,
};

enum class VideoGuiCompositionBaseRole
{
  UNKNOWN,
  OPAQUE_VIDEO,
  TRANSPARENT_CONCEPTUAL_BASE,
};

enum class VideoGuiCompositionResultAlpha
{
  UNKNOWN,
  OPAQUE,
  GUI_ACCUMULATED_COVERAGE,
};

enum class GuiReferenceWhiteRequirement
{
  UNKNOWN,
  NOT_REQUIRED_RELATIVE,
  REQUIRED_PHOTOMETRIC,
};

enum class VideoGuiFinalEncodingStage
{
  UNKNOWN,
  AFTER_LINEAR_COMPOSITION,
};

enum class VideoGuiCompositionQualification
{
  UNKNOWN,
  INVALID,
  QUALIFIED,
};

struct VideoGuiCompositionContract
{
  GuiCompositionColorDomain workingDomain;
  OutputSurfaceEncoding finalEncoding{OutputSurfaceEncoding::SDR};
  OutputColorPrimaries finalPrimaries{OutputColorPrimaries::BT709};
  OutputColorTransfer finalTransfer{OutputColorTransfer::SDR};
  VideoGuiCompositionParticipants participants;
  std::optional<GuiSourceColorDomain> guiSource;
  GuiReferenceWhite guiReferenceWhite;
  GuiReferenceWhiteRequirement referenceWhiteRequirement{
      GuiReferenceWhiteRequirement::UNKNOWN};
  GuiCompositeAlphaSemantics guiCompositeAlpha;
  GuiBlendOperator blendOperator{GuiBlendOperator::UNKNOWN};
  VideoCompositionAlphaDisposition videoAlpha{VideoCompositionAlphaDisposition::UNKNOWN};
  VideoGuiCompositionBaseRole baseRole{VideoGuiCompositionBaseRole::UNKNOWN};
  VideoGuiCompositionResultAlpha resultAlpha{VideoGuiCompositionResultAlpha::UNKNOWN};
  VideoGuiFinalEncodingStage finalEncodingStage{VideoGuiFinalEncodingStage::UNKNOWN};
  VideoGuiCompositionQualification qualification{
      VideoGuiCompositionQualification::UNKNOWN};

  [[nodiscard]] bool IsQualified() const
  {
    return qualification == VideoGuiCompositionQualification::QUALIFIED;
  }
};

[[nodiscard]] std::optional<GuiCompositionColorDomain> ResolveVideoGuiWorkingDomain(
    const VideoOutputContracts& output);

[[nodiscard]] VideoGuiCompositionContract BuildVideoGuiCompositionContract(
    const VideoOutputContractBuildResult& output,
    VideoGuiCompositionParticipants participants,
    std::optional<GuiSourceColorDomain> guiSource,
    GuiReferenceWhite guiReferenceWhite,
    GuiBlendContract guiBlend);

} // namespace KODI::VIDEO
