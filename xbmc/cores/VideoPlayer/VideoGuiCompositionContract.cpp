/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "VideoGuiCompositionContract.h"

#include "VideoOutputContractBuilder.h"

#include <utility>

namespace KODI::VIDEO
{

std::optional<GuiCompositionColorDomain> ResolveVideoGuiWorkingDomain(
    const VideoOutputContracts& output)
{
  if (output.surface.encoding != output.metadata.encoding)
    return std::nullopt;

  switch (output.surface.encoding)
  {
    case OutputSurfaceEncoding::SDR:
      if (output.metadata.primaries != OutputColorPrimaries::BT709 ||
          output.metadata.transfer != OutputColorTransfer::SDR)
        return std::nullopt;
      return GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT709,
                                       GuiColorTransfer::LINEAR,
                                       GuiColorDomainQualification::QUALIFIED};
    case OutputSurfaceEncoding::PQ:
      if (output.metadata.primaries != OutputColorPrimaries::BT2020 ||
          output.metadata.transfer != OutputColorTransfer::PQ)
        return std::nullopt;
      return GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                       GuiColorTransfer::LINEAR,
                                       GuiColorDomainQualification::QUALIFIED};
    case OutputSurfaceEncoding::HLG:
      if (output.metadata.primaries != OutputColorPrimaries::BT2020 ||
          output.metadata.transfer != OutputColorTransfer::HLG)
        return std::nullopt;
      return GuiCompositionColorDomain{GuiColorModel::RGB, GuiColorPrimaries::BT2020,
                                       GuiColorTransfer::LINEAR,
                                       GuiColorDomainQualification::QUALIFIED};
  }

  return std::nullopt;
}

VideoGuiCompositionContract BuildVideoGuiCompositionContract(
    const VideoOutputContractBuildResult& output,
    VideoGuiCompositionParticipants participants,
    std::optional<GuiSourceColorDomain> guiSource,
    GuiReferenceWhite guiReferenceWhite,
    GuiBlendContract guiBlend)
{
  VideoGuiCompositionContract result;
  result.participants = participants;
  result.guiSource = std::move(guiSource);
  result.guiReferenceWhite = guiReferenceWhite;

  if (!output.IsValid() || !participants.IsStructurallyValid())
  {
    result.qualification = VideoGuiCompositionQualification::INVALID;
    return result;
  }

  const auto working = ResolveVideoGuiWorkingDomain(output.contracts);
  if (!working)
  {
    result.qualification = VideoGuiCompositionQualification::UNKNOWN;
    return result;
  }

  result.workingDomain = *working;
  result.finalEncoding = output.contracts.surface.encoding;
  result.finalPrimaries = output.contracts.metadata.primaries;
  result.finalTransfer = output.contracts.metadata.transfer;
  result.finalEncodingStage = VideoGuiFinalEncodingStage::AFTER_LINEAR_COMPOSITION;
  result.videoAlpha = VideoCompositionAlphaDisposition::OPAQUE_BASE;
  result.baseRole = participants.video == VideoGuiCompositionLayerPresence::PRESENT
                        ? VideoGuiCompositionBaseRole::OPAQUE_VIDEO
                        : VideoGuiCompositionBaseRole::TRANSPARENT_CONCEPTUAL_BASE;

  const bool guiPresent = participants.gui == VideoGuiCompositionLayerPresence::PRESENT;
  const bool videoPresent = participants.video == VideoGuiCompositionLayerPresence::PRESENT;
  if (!guiPresent)
  {
    result.referenceWhiteRequirement = GuiReferenceWhiteRequirement::NOT_REQUIRED_RELATIVE;
    result.resultAlpha = videoPresent ? VideoGuiCompositionResultAlpha::OPAQUE
                                      : VideoGuiCompositionResultAlpha::UNKNOWN;
    result.qualification = videoPresent ? VideoGuiCompositionQualification::QUALIFIED
                                        : VideoGuiCompositionQualification::INVALID;
    return result;
  }

  if (!result.guiSource || !result.guiSource->IsStructurallyValid())
  {
    result.qualification = VideoGuiCompositionQualification::INVALID;
    return result;
  }

  if (result.guiSource->qualification != GuiColorDomainQualification::QUALIFIED)
  {
    result.qualification = VideoGuiCompositionQualification::UNKNOWN;
    return result;
  }

  result.referenceWhiteRequirement =
      result.finalEncoding == OutputSurfaceEncoding::SDR
          ? GuiReferenceWhiteRequirement::NOT_REQUIRED_RELATIVE
          : GuiReferenceWhiteRequirement::REQUIRED_PHOTOMETRIC;

  if (result.referenceWhiteRequirement == GuiReferenceWhiteRequirement::REQUIRED_PHOTOMETRIC &&
      (!guiReferenceWhite.IsStructurallyValid() ||
       guiReferenceWhite.qualification != GuiReferenceWhiteQualification::QUALIFIED))
  {
    result.qualification = VideoGuiCompositionQualification::UNKNOWN;
    return result;
  }

  const auto expectedBlend = GuiBlendContract::Canonical(*working);
  if (guiBlend != expectedBlend)
  {
    result.qualification = guiBlend.workingDomain.transfer == GuiColorTransfer::UNKNOWN
                               ? VideoGuiCompositionQualification::UNKNOWN
                               : VideoGuiCompositionQualification::INVALID;
    return result;
  }

  if (QualifyGuiSourceOver(GuiSourceAlphaSemantics::StraightOpacity(), guiBlend) !=
      GuiBlendQualification::VALID)
  {
    result.qualification = VideoGuiCompositionQualification::UNKNOWN;
    return result;
  }

  result.guiCompositeAlpha = GuiCompositeAlphaSemantics::Canonical();
  result.blendOperator = GuiBlendOperator::SOURCE_OVER;
  result.resultAlpha = videoPresent ? VideoGuiCompositionResultAlpha::OPAQUE
                                    : VideoGuiCompositionResultAlpha::GUI_ACCUMULATED_COVERAGE;
  result.qualification = VideoGuiCompositionQualification::QUALIFIED;
  return result;
}

} // namespace KODI::VIDEO
