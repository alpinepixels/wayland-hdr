/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoOutputPreparationCollector.h"

#include "PresentationTargetAuthority.h"

#include "VideoColorRenderExecution.h"
#include "utils/log.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <type_traits>

namespace KODI::VIDEO
{
namespace
{
template<typename Enum>
bool IsValidEnum(Enum value)
{
  if constexpr (std::is_same_v<Enum, OutputPreparationAvailability>)
    return value == Enum::AVAILABLE || value == Enum::INCOMPLETE || value == Enum::UNSUPPORTED;
  if constexpr (std::is_same_v<Enum, OutputPreparationSupport>)
    return value == Enum::SUPPORTED || value == Enum::UNSUPPORTED;
  if constexpr (std::is_same_v<Enum, OutputMetadataPreparationKind>)
    return value == Enum::PREPARED_RESOURCE || value == Enum::NATIVE_SDR ||
           value == Enum::GAMESCOPE_WSI_HDR10;
  if constexpr (std::is_same_v<Enum, OutputSurfaceEncoding>)
    return value == Enum::SDR || value == Enum::PQ || value == Enum::HLG;
  if constexpr (std::is_same_v<Enum, OutputColorPrimaries>)
    return value == Enum::BT709 || value == Enum::BT2020;
  if constexpr (std::is_same_v<Enum, OutputColorTransfer>)
    return value == Enum::SDR || value == Enum::PQ || value == Enum::HLG;
  if constexpr (std::is_same_v<Enum, OutputColorRange>)
    return value == Enum::LIMITED || value == Enum::FULL;
  if constexpr (std::is_same_v<Enum, VideoRenderTargetFormat>)
    return value == Enum::RGBA8 || value == Enum::RGBA16_FLOAT ||
           value == Enum::RGBA16_FLOAT_OR_BETTER;
  if constexpr (std::is_same_v<Enum, GuiCompositeEncoding>)
    return value == Enum::SDR_DIRECT || value == Enum::SDR_IN_PQ || value == Enum::SDR_IN_HLG;
  if constexpr (std::is_same_v<Enum, OutputEncoding>)
    return value == Enum::SDR_BT709 || value == Enum::PQ_BT2020 || value == Enum::HLG_BT2020;
  return false;
}

bool SameIdentity(const VideoPictureIdentity& left, const VideoPictureIdentity& right)
{
  return left.epoch == right.epoch && left.sequence == right.sequence &&
         left.timelineGeneration == right.timelineGeneration;
}

bool SameSurfaceSemantics(const OutputSurfacePreparationPublication& left,
                          const OutputSurfacePreparationPublication& right)
{
  return left.availability == right.availability && left.encoding == right.encoding &&
         left.channelDepth == right.channelDepth && left.range == right.range &&
         left.nativeHlg == right.nativeHlg;
}

bool SameMetadataSemantics(const OutputImageDescriptionPreparationPublication& left,
                           const OutputImageDescriptionPreparationPublication& right)
{
  return left.availability == right.availability && left.encoding == right.encoding &&
         left.primaries == right.primaries && left.transfer == right.transfer &&
         left.range == right.range && left.staticMetadata == right.staticMetadata &&
         left.nativeHlg == right.nativeHlg && left.kind == right.kind;
}

bool SameTargetSemantics(const VideoRenderTargetPreparationPublication& left,
                         const VideoRenderTargetPreparationPublication& right)
{
  return left.availability == right.availability && left.encoding == right.encoding &&
         left.range == right.range && left.allocationWidth == right.allocationWidth &&
         left.allocationHeight == right.allocationHeight && left.format == right.format &&
         left.nativeHlg == right.nativeHlg;
}

bool SameGuiSemantics(const GuiCompositePreparationPublication& left,
                      const GuiCompositePreparationPublication& right)
{
  return left.availability == right.availability && left.encoding == right.encoding &&
         left.sdrReferenceWhiteNits == right.sdrReferenceWhiteNits && left.range == right.range &&
         left.nativeHlg == right.nativeHlg;
}

bool SamePublication(const OutputSurfacePreparationPublication& left,
                     const OutputSurfacePreparationPublication& right)
{
  return SameSurfaceSemantics(left, right);
}

bool SamePublication(const OutputImageDescriptionPreparationPublication& left,
                     const OutputImageDescriptionPreparationPublication& right)
{
  return SameMetadataSemantics(left, right) &&
         left.preparedResourceGeneration == right.preparedResourceGeneration &&
         left.kind == right.kind &&
         left.retainedRuntimeMetadata == right.retainedRuntimeMetadata;
}

bool SamePublication(const VideoRenderTargetPreparationPublication& left,
                     const VideoRenderTargetPreparationPublication& right)
{
  return SameTargetSemantics(left, right) && SameIdentity(left.identity, right.identity) &&
         left.handle == right.handle && left.rendererGeneration == right.rendererGeneration &&
         left.executionContextGeneration == right.executionContextGeneration &&
         left.systemNeutral == right.systemNeutral;
}

bool SamePublication(const GuiCompositePreparationPublication& left,
                     const GuiCompositePreparationPublication& right)
{
  return SameGuiSemantics(left, right) &&
         left.preparedResourceGeneration == right.preparedResourceGeneration;
}

template<typename Publication>
bool HasCommonValidFields(const Publication& publication)
{
  return publication.publicationGeneration != 0 && IsValidEnum(publication.availability);
}

bool IsValid(const OutputSurfacePreparationPublication& value)
{
  return HasCommonValidFields(value) && IsValidEnum(value.encoding) &&
         (!value.range || IsValidEnum(*value.range)) && IsValidEnum(value.nativeHlg) &&
         (value.availability != OutputPreparationAvailability::AVAILABLE ||
          value.channelDepth != 0);
}

bool IsValid(const OutputImageDescriptionPreparationPublication& value)
{
  const bool common = HasCommonValidFields(value) && IsValidEnum(value.encoding) &&
                      IsValidEnum(value.primaries) && IsValidEnum(value.transfer) &&
                      (!value.range || IsValidEnum(*value.range)) &&
                      IsValidEnum(value.staticMetadata) && IsValidEnum(value.nativeHlg) &&
                      IsValidEnum(value.kind);
  if (!common)
    return false;
  if (value.retainedRuntimeMetadata &&
      (!value.retainedRuntimeMetadata->IsValid() ||
       value.kind != OutputMetadataPreparationKind::PREPARED_RESOURCE ||
       value.availability != OutputPreparationAvailability::AVAILABLE ||
       value.encoding != OutputSurfaceEncoding::PQ || value.preparedResourceGeneration == 0))
    return false;
  if (value.kind == OutputMetadataPreparationKind::PREPARED_RESOURCE)
    return value.availability != OutputPreparationAvailability::AVAILABLE ||
           value.preparedResourceGeneration != 0;
  if (value.kind == OutputMetadataPreparationKind::GAMESCOPE_WSI_HDR10)
    return value.preparedResourceGeneration == 0 &&
           (value.availability != OutputPreparationAvailability::AVAILABLE ||
            (value.encoding == OutputSurfaceEncoding::PQ &&
             value.primaries == OutputColorPrimaries::BT2020 &&
             value.transfer == OutputColorTransfer::PQ &&
             value.staticMetadata == OutputPreparationSupport::SUPPORTED &&
             value.nativeHlg == OutputPreparationSupport::UNSUPPORTED));
  return value.preparedResourceGeneration == 0 &&
         (value.availability != OutputPreparationAvailability::AVAILABLE ||
          (value.encoding == OutputSurfaceEncoding::SDR &&
           value.primaries == OutputColorPrimaries::BT709 &&
           value.transfer == OutputColorTransfer::SDR &&
           value.staticMetadata == OutputPreparationSupport::UNSUPPORTED &&
           value.nativeHlg == OutputPreparationSupport::UNSUPPORTED));
}

bool IsValid(const VideoRenderTargetPreparationPublication& value)
{
  // A non-AVAILABLE target carries no exact render-target authority. The
  // independently-owned producer uses OutputEncoding::INVALID when a physical
  // target lifetime is retired, while AVAILABLE remains strictly qualified.
  const bool validEncoding =
      IsValidEnum(value.encoding) ||
      (value.availability != OutputPreparationAvailability::AVAILABLE &&
       value.encoding == OutputEncoding::INVALID);

  return HasCommonValidFields(value) && validEncoding &&
         (!value.range || IsValidEnum(*value.range)) && IsValidEnum(value.format) &&
         IsValidEnum(value.nativeHlg) &&
         (value.availability != OutputPreparationAvailability::AVAILABLE ||
          (value.systemNeutral
               ? (value.handle.IsReservedPresentation() && value.rendererGeneration != 0 &&
                  value.executionContextGeneration != 0 && value.allocationWidth != 0 &&
                  value.allocationHeight != 0)
               : (value.identity.IsValid() && value.identity.timelineGeneration != 0 &&
                  value.handle.HasGeneration() && value.handle.index >= 0 &&
                  value.rendererGeneration != 0 && value.executionContextGeneration != 0 &&
                  value.allocationWidth != 0 && value.allocationHeight != 0)));
}

bool IsValid(const GuiCompositePreparationPublication& value)
{
  return HasCommonValidFields(value) && IsValidEnum(value.encoding) &&
         (!value.range || IsValidEnum(*value.range)) && IsValidEnum(value.nativeHlg) &&
         (value.availability != OutputPreparationAvailability::AVAILABLE ||
          (std::isfinite(value.sdrReferenceWhiteNits) && value.sdrReferenceWhiteNits > 0.0F));
}

} // namespace

template<typename Publication, typename Equal>
OutputPreparationPublicationResult VideoOutputPreparationCollector::PublishRecord(
    const Publication& publication, std::optional<Record<Publication>>& record, Equal sameSemantics)
{
  if (!IsValid(publication))
    return {OutputPreparationPublicationStatus::INVALID, record ? record->semanticGeneration : 0,
            publication.publicationGeneration};
  if (record && publication.publicationGeneration < record->publication.publicationGeneration)
    return {OutputPreparationPublicationStatus::STALE, record->semanticGeneration,
            publication.publicationGeneration};
  if (record && publication.publicationGeneration == record->publication.publicationGeneration)
  {
    return {SamePublication(publication, record->publication)
                ? OutputPreparationPublicationStatus::UNCHANGED
                : OutputPreparationPublicationStatus::STALE,
            record->semanticGeneration, publication.publicationGeneration};
  }

  const bool unchanged = record && sameSemantics(publication, record->publication);
  uint64_t generation = record ? record->semanticGeneration : 1;
  if (!unchanged && record)
  {
    if (generation == std::numeric_limits<uint64_t>::max())
      return {OutputPreparationPublicationStatus::GENERATION_EXHAUSTED, generation,
              publication.publicationGeneration};
    ++generation;
  }
  record = Record<Publication>{publication, generation};
  return {unchanged ? OutputPreparationPublicationStatus::UNCHANGED
                    : OutputPreparationPublicationStatus::PUBLISHED,
          generation, publication.publicationGeneration};
}

namespace
{
VideoOutputPreparationStatus MissingStatus(OutputPreparationAvailability availability,
                                           VideoOutputPreparationStatus incomplete,
                                           VideoOutputPreparationStatus unsupported)
{
  return availability == OutputPreparationAvailability::INCOMPLETE ? incomplete : unsupported;
}
} // namespace

OutputPreparationPublicationResult VideoOutputPreparationCollector::PublishSurface(
    const OutputSurfacePreparationPublication& publication)
{
  return PublishRecord(publication, m_surface, SameSurfaceSemantics);
}

OutputPreparationPublicationResult VideoOutputPreparationCollector::PublishImageDescription(
    const OutputImageDescriptionPreparationPublication& publication)
{
  return PublishRecord(publication, m_metadata, SameMetadataSemantics);
}

OutputPreparationPublicationResult VideoOutputPreparationCollector::PublishRenderTarget(
    const VideoRenderTargetPreparationPublication& publication)
{
  return PublishRecord(publication, m_target, SameTargetSemantics);
}

OutputPreparationPublicationResult VideoOutputPreparationCollector::PublishGui(
    const GuiCompositePreparationPublication& publication)
{
  return PublishRecord(publication, m_gui, SameGuiSemantics);
}

VideoOutputPreparationResult VideoOutputPreparationCollector::Prepare(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputColorState& desiredOutput,
    uint64_t executionContextGeneration,
    std::optional<OutputEnvironmentSnapshot> outputEnvironment) const
{
  VideoOutputPreparationResult result;
  if (!authorization.IsValid())
  {
    result.status = VideoOutputPreparationStatus::INVALID_AUTHORIZATION;
    return result;
  }
  if (!IsVideoColorOutputStateValid(desiredOutput))
  {
    result.status = VideoOutputPreparationStatus::INVALID_OUTPUT_STATE;
    return result;
  }
  if (!m_surface)
  {
    result.status = VideoOutputPreparationStatus::MISSING_SURFACE;
    return result;
  }
  if (!m_metadata)
  {
    result.status = VideoOutputPreparationStatus::MISSING_OUTPUT_METADATA;
    return result;
  }
  if (!m_target)
  {
    result.status = VideoOutputPreparationStatus::MISSING_RENDER_TARGET;
    return result;
  }
  if (!m_gui)
  {
    result.status = VideoOutputPreparationStatus::MISSING_GUI;
    return result;
  }

  if (m_surface->publication.availability != OutputPreparationAvailability::AVAILABLE)
  {
    result.status = MissingStatus(m_surface->publication.availability,
                                  VideoOutputPreparationStatus::INCOMPLETE_SURFACE,
                                  VideoOutputPreparationStatus::UNSUPPORTED_SURFACE);
    return result;
  }
  if (m_metadata->publication.availability != OutputPreparationAvailability::AVAILABLE)
  {
    result.status = MissingStatus(m_metadata->publication.availability,
                                  VideoOutputPreparationStatus::INCOMPLETE_OUTPUT_METADATA,
                                  VideoOutputPreparationStatus::UNSUPPORTED_OUTPUT_METADATA);
    return result;
  }
  if (m_target->publication.availability != OutputPreparationAvailability::AVAILABLE)
  {
    result.status = MissingStatus(m_target->publication.availability,
                                  VideoOutputPreparationStatus::INCOMPLETE_RENDER_TARGET,
                                  VideoOutputPreparationStatus::UNSUPPORTED_RENDER_TARGET);
    return result;
  }
  if (m_gui->publication.availability != OutputPreparationAvailability::AVAILABLE)
  {
    result.status =
        MissingStatus(m_gui->publication.availability, VideoOutputPreparationStatus::INCOMPLETE_GUI,
                      VideoOutputPreparationStatus::UNSUPPORTED_GUI);
    return result;
  }
  if (!m_surface->publication.range)
  {
    result.status = VideoOutputPreparationStatus::INCOMPLETE_SURFACE;
    return result;
  }
  if (!m_metadata->publication.range)
  {
    result.status = VideoOutputPreparationStatus::INCOMPLETE_OUTPUT_METADATA;
    return result;
  }
  if (!m_target->publication.range)
  {
    result.status = VideoOutputPreparationStatus::INCOMPLETE_RENDER_TARGET;
    return result;
  }
  if (!m_gui->publication.range)
  {
    result.status = VideoOutputPreparationStatus::INCOMPLETE_GUI;
    return result;
  }
  const auto& target = m_target->publication;
  const bool systemNeutralTarget = target.systemNeutral &&
                                   authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL;
  if ((!systemNeutralTarget &&
       (!SameIdentity(target.identity, authorization.identity) ||
        target.handle != authorization.handle)) ||
      target.rendererGeneration != authorization.rendererGeneration ||
      executionContextGeneration == 0 ||
      target.executionContextGeneration != executionContextGeneration)
  {
    const bool identityMatch =
        SameIdentity(target.identity, authorization.identity);
    const bool handleMatch =
        target.handle == authorization.handle;
    const bool rendererMatch =
        target.rendererGeneration == authorization.rendererGeneration;
    const bool executionMatch =
        target.executionContextGeneration == executionContextGeneration;
    const bool neutralPair =
        target.systemNeutral &&
        authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL;

    CLog::Log(LOGERROR,
              "TRANSITION-T-STALE "
              "targetNeutral={} authOwner={} neutralPair={} "
              "identityMatch={} "
              "targetIdentity={}:{}:{} authIdentity={}:{}:{} "
              "handleMatch={} targetHandle={} authHandle={} "
              "rendererMatch={} targetRenderer={} authRenderer={} "
              "executionMatch={} targetExecution={} requestedExecution={}",
              target.systemNeutral, static_cast<int>(authorization.owner), neutralPair,
              identityMatch, target.identity.epoch, target.identity.sequence,
              target.identity.timelineGeneration, authorization.identity.epoch,
              authorization.identity.sequence, authorization.identity.timelineGeneration,
              handleMatch, target.handle.ToString(), authorization.handle.ToString(), rendererMatch,
              target.rendererGeneration, authorization.rendererGeneration, executionMatch,
              target.executionContextGeneration, executionContextGeneration);

    result.status = VideoOutputPreparationStatus::STALE_RENDER_TARGET;
    return result;
  }

  result.preparation.surface = {m_surface->semanticGeneration, m_surface->publication.encoding,
                                m_surface->publication.channelDepth, *m_surface->publication.range,
                                m_surface->publication.nativeHlg};
  result.preparation.metadata = {
      m_metadata->semanticGeneration,
      m_metadata->publication.encoding,
      m_metadata->publication.primaries,
      m_metadata->publication.transfer,
      *m_metadata->publication.range,
      m_metadata->publication.staticMetadata,
      m_metadata->publication.nativeHlg,
      m_metadata->publication.preparedResourceGeneration,
      m_metadata->publication.kind,
      m_metadata->publication.retainedRuntimeMetadata};
  result.preparation.target = {m_target->semanticGeneration,
                               target.executionContextGeneration,
                               target.encoding,
                               *target.range,
                               target.allocationWidth,
                               target.allocationHeight,
                               target.format,
                               target.nativeHlg};
  result.preparation.gui = {m_gui->semanticGeneration, m_gui->publication.encoding,
                            m_gui->publication.sdrReferenceWhiteNits, *m_gui->publication.range,
                            m_gui->publication.nativeHlg,
                            m_gui->publication.preparedResourceGeneration};

  const VideoOutputPolicyContract policy{desiredOutput, authorization.rendererGeneration,
                                         authorization.displayGeneration,
                                         authorization.settingsGeneration,
                                         std::move(outputEnvironment)};
  const auto built = BuildVideoOutputContracts(policy, result.preparation);
  switch (built.status)
  {
    case VideoOutputContractBuildStatus::VALID:
      result.status = VideoOutputPreparationStatus::VALID;
      break;
    case VideoOutputContractBuildStatus::STATIC_METADATA_UNSUPPORTED:
      result.status = VideoOutputPreparationStatus::STATIC_METADATA_UNSUPPORTED;
      break;
    case VideoOutputContractBuildStatus::NATIVE_HLG_PATH_UNPROVEN:
      result.status = VideoOutputPreparationStatus::NATIVE_HLG_UNSUPPORTED;
      break;
    case VideoOutputContractBuildStatus::INVALID_OUTPUT_STATE:
      result.status = VideoOutputPreparationStatus::INVALID_OUTPUT_STATE;
      break;
    default:
      result.status = VideoOutputPreparationStatus::INCOHERENT_FACTS;
      break;
  }
  return result;
}

VideoOutputPreparationResult VideoOutputPreparationCollector::PrepareForCurrentTarget(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputColorState& desiredOutput,
    std::optional<OutputEnvironmentSnapshot> outputEnvironment) const
{
  if (!authorization.IsValid())
    return {VideoOutputPreparationStatus::INVALID_AUTHORIZATION, {}};
  if (!IsVideoColorOutputStateValid(desiredOutput))
    return {VideoOutputPreparationStatus::INVALID_OUTPUT_STATE, {}};
  if (!m_target)
    return {VideoOutputPreparationStatus::MISSING_RENDER_TARGET, {}};

  const auto& target = m_target->publication;
  // Promotion may have adopted the candidate's exact T just before selection
  // advanced. Keep the independently valid S/I/G and target semantic generation,
  // but do not admit that old frame into strict preparation for the new picture.
  // The next exact target publication will re-enter through the normal producer
  // path; no timer, synthetic publication or qualification reset is needed.
  if (target.availability == OutputPreparationAvailability::AVAILABLE &&
      !HasExactRenderTargetQualification(authorization, target.executionContextGeneration))
    return {VideoOutputPreparationStatus::WAITING_CURRENT_RENDER_TARGET, {}};

  return Prepare(authorization, desiredOutput, target.executionContextGeneration,
                 std::move(outputEnvironment));
}

bool VideoOutputPreparationCollector::HasExactRenderTargetQualification(
    const OutputPresentationAuthorization& authorization,
    uint64_t executionContextGeneration) const
{
  if (!authorization.IsValid() || executionContextGeneration == 0 || !m_target)
    return false;

  const auto& target = m_target->publication;
  return target.availability == OutputPreparationAvailability::AVAILABLE &&
         (target.systemNeutral && authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL
              ? true
              : SameIdentity(target.identity, authorization.identity) &&
                    target.handle == authorization.handle) &&
         target.rendererGeneration == authorization.rendererGeneration &&
         target.executionContextGeneration == executionContextGeneration &&
         ((target.systemNeutral &&
           authorization.owner == OutputAuthorizationOwner::SYSTEM_NEUTRAL) ||
          (!target.systemNeutral && authorization.owner != OutputAuthorizationOwner::SYSTEM_NEUTRAL));
}

std::optional<OutputSurfacePreparationPublication>
VideoOutputPreparationCollector::StoredSurfacePreparation() const
{
  if (!m_surface)
    return std::nullopt;
  return m_surface->publication;
}

std::optional<uint64_t>
VideoOutputPreparationCollector::StoredRenderTargetExecutionContextGeneration() const
{
  if (!m_target)
    return std::nullopt;

  return m_target->publication.executionContextGeneration;
}

OutputPreparationComponentMask VideoOutputPreparationCollector::StoredComponentMask() const
{
  uint8_t mask{0};
  if (m_surface)
    mask |= static_cast<uint8_t>(OutputPreparationComponentMask::SURFACE);
  if (m_metadata)
    mask |= static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA);
  if (m_target)
    mask |= static_cast<uint8_t>(OutputPreparationComponentMask::RENDER_TARGET);
  if (m_gui)
    mask |= static_cast<uint8_t>(OutputPreparationComponentMask::GUI);
  return static_cast<OutputPreparationComponentMask>(mask);
}

size_t VideoOutputPreparationCollector::StoredComponentCount() const
{
  return static_cast<size_t>(m_surface.has_value()) + static_cast<size_t>(m_metadata.has_value()) +
         static_cast<size_t>(m_target.has_value()) + static_cast<size_t>(m_gui.has_value());
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishSurface(
    const OutputSurfacePreparationPublication& publication)
{
  std::scoped_lock lock(m_mutex);
  return m_collector.PublishSurface(publication);
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishImageDescription(
    const OutputImageDescriptionPreparationPublication& publication)
{
  std::scoped_lock lock(m_mutex);
  if (publication.retainedRuntimeMetadata)
    return {OutputPreparationPublicationStatus::INVALID, 0, publication.publicationGeneration};
  return m_collector.PublishImageDescription(publication);
}

bool VideoOutputPreparationAuthority::PublishRetainedRuntimeMetadata(
    OutputImageDescriptionPreparationPublication publication,
    const OutputPresentationAuthorization& authorization,
    const VideoOutputPolicyContract& policy,
    uint64_t executionContextGeneration,
    const VideoOutputContracts& committed)
{
  std::scoped_lock lock(m_mutex);
  if (!publication.retainedRuntimeMetadata ||
      (static_cast<uint8_t>(m_collector.StoredComponentMask()) &
       static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA)))
    return false;

  // A timeline reset starts an empty collector. This is the first logical
  // publication in that lifetime; the physical resource generation is unchanged.
  publication.publicationGeneration = 1;
  auto recovered = m_collector;
  if (recovered.PublishImageDescription(publication).status !=
      OutputPreparationPublicationStatus::PUBLISHED)
    return false;
  const auto preparation = recovered.Prepare(authorization, policy.desiredOutput,
                                             executionContextGeneration, policy.outputEnvironment);
  if (!preparation.IsValid())
    return false;
  const auto built = BuildVideoOutputContracts(policy, preparation.preparation);
  if (!built.IsValid() || !HasSameVideoOutputContracts(built.contracts, committed))
    return false;
  m_collector = std::move(recovered);
  return true;
}

bool VideoOutputPreparationAuthority::PublishRetainedPqTimelineOutput(
    VideoRenderTargetPreparationPublication target,
    OutputImageDescriptionPreparationPublication metadata,
    const OutputPresentationAuthorization& authorization,
    const VideoOutputPolicyContract& policy,
    uint64_t executionContextGeneration,
    const VideoOutputContracts& committed)
{
  std::scoped_lock lock(m_mutex);
  const auto mask = m_collector.StoredComponentMask();
  if (!metadata.retainedRuntimeMetadata ||
      (static_cast<uint8_t>(mask) &
       (static_cast<uint8_t>(OutputPreparationComponentMask::OUTPUT_METADATA) |
        static_cast<uint8_t>(OutputPreparationComponentMask::RENDER_TARGET))) ||
      !authorization.IsValid() || target.identity != authorization.identity ||
      target.handle != authorization.handle ||
      target.rendererGeneration != authorization.rendererGeneration ||
      target.executionContextGeneration != executionContextGeneration ||
      !committed.videoRenderTargetRequired ||
      committed.surface.encoding != OutputSurfaceEncoding::PQ ||
      m_lastRenderTargetPublicationGeneration == std::numeric_limits<uint64_t>::max())
    return false;

  target.publicationGeneration = m_lastRenderTargetPublicationGeneration + 1;
  metadata.publicationGeneration = 1;
  auto recovered = m_collector;
  if (recovered.PublishRenderTarget(target).status !=
          OutputPreparationPublicationStatus::PUBLISHED ||
      recovered.PublishImageDescription(metadata).status !=
          OutputPreparationPublicationStatus::PUBLISHED)
    return false;
  const auto preparation = recovered.Prepare(authorization, policy.desiredOutput,
                                             executionContextGeneration, policy.outputEnvironment);
  if (!preparation.IsValid())
    return false;
  const auto built = BuildVideoOutputContracts(policy, preparation.preparation);
  if (!built.IsValid() || !HasSameVideoOutputContracts(built.contracts, committed))
    return false;
  m_collector = std::move(recovered);
  m_lastRenderTargetPublicationGeneration = target.publicationGeneration;
  return true;
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishRenderTarget(
    const VideoRenderTargetPreparationPublication& publication)
{
  std::scoped_lock lock(m_mutex);
  const auto result = m_collector.PublishRenderTarget(publication);
  if (result.status == OutputPreparationPublicationStatus::PUBLISHED ||
      result.status == OutputPreparationPublicationStatus::UNCHANGED)
  {
    m_lastRenderTargetPublicationGeneration =
        std::max(m_lastRenderTargetPublicationGeneration, publication.publicationGeneration);
  }
  return result;
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishFrameRenderTarget(
      const PresentationTargetAuthority& targets,
      const VideoPresentationWorkTicket& ticket,
      const CandidateFrameExecutionAuthorization* candidate,
      VideoRenderTargetPreparationPublication publication)
{
  std::scoped_lock lock(m_mutex);
  // Sample physical roles while serialized with candidate publication and collector transfer.
  // A copied completion cannot write through the transfer into the successor's collector.
  const auto physical = targets.Snapshot();
  const auto& destination = candidate ? physical.preparing : physical.active;
  if (!ticket.IsValid() || !destination || destination->generation.value != ticket.presentationTargetGeneration ||
      destination->identity != ticket.presentationTargetIdentity ||
      publication.identity != ticket.source || publication.handle != ticket.handle ||
      publication.rendererGeneration != ticket.rendererPolicyGeneration ||
      publication.executionContextGeneration != ticket.executionContextGeneration ||
      publication.systemNeutral)
    return {OutputPreparationPublicationStatus::STALE, 0, 0};
  if (candidate)
  {
    const auto& binding = candidate->executionBinding;
    if (candidate->frameIdentity != ticket.source || candidate->frameHandle != ticket.handle ||
        candidate->rendererExecutionGeneration != ticket.rendererExecutionGeneration ||
        candidate->rendererLifecycleGeneration != ticket.rendererLifecycleGeneration ||
        candidate->candidateScope.displayGeneration != ticket.displayPolicyGeneration ||
        candidate->candidateScope.settingsGeneration != ticket.settingsPolicyGeneration ||
        binding.owner.value != ticket.runtimeOwnerIdentity ||
        binding.runtimeGeneration != ticket.runtimeGeneration ||
        binding.presentationGeneration != destination->generation ||
        binding.presentationIdentity != destination->identity ||
        binding.outputPolicy.authorityIdentity != ticket.outputPolicyAuthorityIdentity ||
        binding.outputPolicy.generation != ticket.outputPolicyGeneration)
      return {OutputPreparationPublicationStatus::STALE, 0, 0};
    return PublishCandidateRenderTargetLocked(*candidate, publication);
  }
  if (m_candidate && m_candidate->scope.presentationGeneration == destination->generation &&
      m_candidate->scope.presentationIdentity == destination->identity)
    return {OutputPreparationPublicationStatus::STALE, 0, 0};
  return PublishNextRenderTargetLocked(publication);
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishNextRenderTarget(
    VideoRenderTargetPreparationPublication publication)
{
  std::scoped_lock lock(m_mutex);
  return PublishNextRenderTargetLocked(publication);
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishNextRenderTargetLocked(
    VideoRenderTargetPreparationPublication publication)
{
  if (m_lastRenderTargetPublicationGeneration == std::numeric_limits<uint64_t>::max())
    return {OutputPreparationPublicationStatus::GENERATION_EXHAUSTED, 0,
            m_lastRenderTargetPublicationGeneration};

  // Assign and consume the ordering value under the same lock as publication. A valid
  // preparation can outlive a later candidate failure, so unused numbers are intentionally not
  // reclaimed or reused.
  publication.publicationGeneration = ++m_lastRenderTargetPublicationGeneration;
  return m_collector.PublishRenderTarget(publication);
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishGui(
    const GuiCompositePreparationPublication& publication)
{
  std::scoped_lock lock(m_mutex);
  return m_collector.PublishGui(publication);
}

VideoOutputPreparationResult VideoOutputPreparationAuthority::Prepare(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputColorState& desiredOutput,
    uint64_t executionContextGeneration,
    std::optional<OutputEnvironmentSnapshot> outputEnvironment) const
{
  std::scoped_lock lock(m_mutex);
  return m_collector.Prepare(authorization, desiredOutput, executionContextGeneration,
                             std::move(outputEnvironment));
}

VideoOutputPreparationResult VideoOutputPreparationAuthority::PrepareForCurrentTarget(
    const OutputPresentationAuthorization& authorization,
    const VideoOutputColorState& desiredOutput,
    std::optional<OutputEnvironmentSnapshot> outputEnvironment) const
{
  // Select, qualify and evaluate the same stored publication under one lock.
  std::scoped_lock lock(m_mutex);
  return m_collector.PrepareForCurrentTarget(authorization, desiredOutput,
                                             std::move(outputEnvironment));
}

bool VideoOutputPreparationAuthority::HasExactRenderTargetQualification(
    const OutputPresentationAuthorization& authorization,
    uint64_t executionContextGeneration) const
{
  std::scoped_lock lock(m_mutex);
  return m_collector.HasExactRenderTargetQualification(authorization, executionContextGeneration);
}

std::optional<OutputSurfacePreparationPublication>
VideoOutputPreparationAuthority::StoredSurfacePreparation() const
{
  std::scoped_lock lock(m_mutex);
  return m_collector.StoredSurfacePreparation();
}

std::optional<uint64_t>
VideoOutputPreparationAuthority::StoredRenderTargetExecutionContextGeneration() const
{
  std::scoped_lock lock(m_mutex);
  return m_collector.StoredRenderTargetExecutionContextGeneration();
}

OutputPreparationComponentMask VideoOutputPreparationAuthority::StoredComponentMask() const
{
  std::scoped_lock lock(m_mutex);
  return m_collector.StoredComponentMask();
}

size_t VideoOutputPreparationAuthority::StoredComponentCount() const
{
  std::scoped_lock lock(m_mutex);
  return m_collector.StoredComponentCount();
}

uint64_t VideoOutputPreparationAuthority::QualificationGeneration() const
{
  std::scoped_lock lock(m_mutex);
  return m_qualificationGeneration;
}

bool VideoOutputPreparationAuthority::BeginCandidate(
    const VideoOutputPreparationCandidateScope& scope)
{
  if (!scope.IsValid())
    return false;
  std::scoped_lock lock(m_mutex);
  if (m_candidate && m_candidate->scope == scope)
    return true;
  m_candidate.emplace(
      CandidateRecord{scope, {}, std::nullopt, std::nullopt, std::nullopt});
  return true;
}

bool VideoOutputPreparationAuthority::CandidateMatches(
    const VideoOutputPreparationCandidateScope& scope) const
{
  std::scoped_lock lock(m_mutex);
  return scope.IsValid() && m_candidate && m_candidate->scope == scope;
}

std::optional<VideoOutputPreparationCandidateScope>
VideoOutputPreparationAuthority::CandidateScope() const
{
  std::scoped_lock lock(m_mutex);
  return m_candidate ? std::optional{m_candidate->scope} : std::nullopt;
}

std::optional<OutputPreparationComponentMask>
VideoOutputPreparationAuthority::CandidateStoredComponentMask(
    const VideoOutputPreparationCandidateScope& scope) const
{
  std::scoped_lock lock(m_mutex);
  if (!scope.IsValid() || !m_candidate || m_candidate->scope != scope)
    return std::nullopt;
  return m_candidate->collector.StoredComponentMask();
}

bool VideoOutputPreparationAuthority::RefreshCandidateFrameScope(
    const VideoOutputPreparationCandidateScope& current,
    const VideoOutputPreparationCandidateScope& next)
{
  if (!current.IsValid() || !next.IsValid() ||
      current.sourceIdentity.epoch != next.sourceIdentity.epoch ||
      current.sourceIdentity.timelineGeneration != next.sourceIdentity.timelineGeneration ||
      next.sourceIdentity.sequence < current.sourceIdentity.sequence ||
      next.intentGeneration < current.intentGeneration)
    return false;

  auto normalizedNext = next;
  normalizedNext.sourceIdentity = current.sourceIdentity;
  normalizedNext.intentGeneration = current.intentGeneration;
  if (normalizedNext != current)
    return false;

  std::scoped_lock lock(m_mutex);
  if (!m_candidate || m_candidate->scope != current || m_candidate->correlation ||
      m_candidate->prepared)
    return false;

  if (next == current)
    return true;

  // S/I/G and their immutable native resource generations remain bound to
  // this runtime candidate. Only the exact per-picture render-target fact is
  // retired; a fresh T publication must qualify the next frame before use.
  m_candidate->collector.ClearRenderTarget();
  m_candidate->targetFrameAuthorization.reset();
  m_candidate->scope = next;
  return true;
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishCandidateSurface(
    const VideoOutputPreparationCandidateScope& scope,
    const OutputSurfacePreparationPublication& publication)
{
  std::scoped_lock lock(m_mutex);
  if (!scope.IsValid() || !m_candidate || m_candidate->scope != scope)
    return {OutputPreparationPublicationStatus::STALE, 0, publication.publicationGeneration};
  const auto contract = ExpectedVideoGuiDomainContract(scope);
  if (publication.availability == OutputPreparationAvailability::AVAILABLE &&
      (!contract || publication.encoding != contract->surfaceEncoding ||
       publication.channelDepth != contract->surfaceChannelDepth ||
       publication.range != scope.presentationIdentity.output.range))
    return {OutputPreparationPublicationStatus::INVALID, 0, publication.publicationGeneration};
  return m_candidate->collector.PublishSurface(publication);
}

OutputPreparationPublicationResult
VideoOutputPreparationAuthority::PublishCandidateImageDescription(
    const VideoOutputPreparationCandidateScope& scope,
    const OutputImageDescriptionPreparationPublication& publication)
{
  std::scoped_lock lock(m_mutex);
  if (!scope.IsValid() || !m_candidate || m_candidate->scope != scope)
    return {OutputPreparationPublicationStatus::STALE, 0, publication.publicationGeneration};
  const auto contract = ExpectedVideoGuiDomainContract(scope);
  if (publication.retainedRuntimeMetadata ||
      (publication.availability == OutputPreparationAvailability::AVAILABLE &&
      (!contract || publication.kind != contract->metadataKind ||
       publication.preparedResourceGeneration != scope.imageDescriptionResourceGeneration ||
       publication.encoding != contract->surfaceEncoding ||
       publication.primaries != contract->primaries ||
       publication.transfer != contract->transfer ||
       (contract->metadataKind == OutputMetadataPreparationKind::NATIVE_SDR &&
        (publication.staticMetadata != OutputPreparationSupport::UNSUPPORTED ||
         publication.nativeHlg != OutputPreparationSupport::UNSUPPORTED)) ||
       publication.nativeHlg != OutputPreparationSupport::UNSUPPORTED ||
       publication.range != scope.presentationIdentity.output.range)))
    return {OutputPreparationPublicationStatus::INVALID, 0, publication.publicationGeneration};
  return m_candidate->collector.PublishImageDescription(publication);
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishCandidateRenderTarget(
    const VideoOutputPreparationCandidateScope& scope,
    VideoRenderTargetPreparationPublication publication)
{
  // A candidate scope is stable output-environment authority, not proof that a
  // particular decoded frame was admitted on that candidate. Candidate T must
  // enter only through the overload carrying the frame-owned admission proof.
  static_cast<void>(scope);
  return {OutputPreparationPublicationStatus::INVALID, 0, publication.publicationGeneration};
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishCandidateRenderTarget(
    const CandidateFrameExecutionAuthorization& authorization,
    VideoRenderTargetPreparationPublication publication)
{
  std::scoped_lock lock(m_mutex);
  return PublishCandidateRenderTargetLocked(authorization, publication);
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishCandidateRenderTargetLocked(
    const CandidateFrameExecutionAuthorization& authorization,
    VideoRenderTargetPreparationPublication publication)
{
  if (!authorization.IsValid() || !m_candidate ||
      !HasSameCandidateOutputEnvironment(authorization.candidateScope, m_candidate->scope) ||
      authorization.frameIdentity.epoch != m_candidate->scope.sourceIdentity.epoch ||
      authorization.frameIdentity.timelineGeneration !=
          m_candidate->scope.sourceIdentity.timelineGeneration ||
      authorization.candidateScope.intentGeneration > m_candidate->scope.intentGeneration ||
      m_candidate->correlation || m_candidate->prepared)
    return {OutputPreparationPublicationStatus::STALE, 0, publication.publicationGeneration};

  const auto contract = ExpectedVideoGuiDomainContract(authorization.candidateScope);
  if (publication.availability == OutputPreparationAvailability::AVAILABLE &&
      (!contract || publication.encoding != contract->targetEncoding ||
       publication.identity != authorization.frameIdentity ||
       publication.handle != authorization.frameHandle ||
       publication.rendererGeneration != authorization.rendererGeneration ||
       publication.executionContextGeneration !=
           authorization.executionBinding.executionContextGeneration ||
       publication.systemNeutral ||
       authorization.executionBinding.owner != authorization.candidateScope.runtimeCandidateOwner ||
       authorization.executionBinding.runtimeGeneration !=
           authorization.candidateScope.runtimeGeneration))
    return {OutputPreparationPublicationStatus::INVALID, 0, publication.publicationGeneration};
  if (m_candidate->targetFrameAuthorization &&
      m_candidate->targetFrameAuthorization->frameIdentity.sequence >
          authorization.frameIdentity.sequence)
    return {OutputPreparationPublicationStatus::STALE, 0, publication.publicationGeneration};
  if (m_lastRenderTargetPublicationGeneration == std::numeric_limits<uint64_t>::max())
    return {OutputPreparationPublicationStatus::GENERATION_EXHAUSTED, 0,
            m_lastRenderTargetPublicationGeneration};
  publication.publicationGeneration = ++m_lastRenderTargetPublicationGeneration;
  const auto result = m_candidate->collector.PublishRenderTarget(publication);
  if (result.status == OutputPreparationPublicationStatus::PUBLISHED ||
      result.status == OutputPreparationPublicationStatus::UNCHANGED)
    m_candidate->targetFrameAuthorization = authorization;
  return result;
}

OutputPreparationPublicationResult VideoOutputPreparationAuthority::PublishCandidateGui(
    const VideoOutputPreparationCandidateScope& scope,
    const GuiCompositePreparationPublication& publication)
{
  std::scoped_lock lock(m_mutex);
  if (!scope.IsValid() || !m_candidate || m_candidate->scope != scope)
    return {OutputPreparationPublicationStatus::STALE, 0, publication.publicationGeneration};
  const auto contract = ExpectedVideoGuiDomainContract(scope);
  if (publication.availability == OutputPreparationAvailability::AVAILABLE &&
      (!contract || publication.encoding != contract->guiEncoding ||
       publication.preparedResourceGeneration != scope.runtimeGeneration ||
       publication.range != scope.presentationIdentity.output.range ||
       (scope.nativeLinearSdr &&
        !scope.nativeLinearSdr->MatchesReferenceWhite(publication.sdrReferenceWhiteNits))))
    return {OutputPreparationPublicationStatus::INVALID, 0, publication.publicationGeneration};
  return m_candidate->collector.PublishGui(publication);
}

VideoOutputPreparationResult VideoOutputPreparationAuthority::PrepareCandidate(
    const VideoOutputPreparationCandidateScope& scope,
    const OutputPresentationAuthorization& authorization,
    const VideoOutputColorState& desiredOutput,
    uint64_t executionContextGeneration,
    std::optional<OutputEnvironmentSnapshot> outputEnvironment)
{
  std::scoped_lock lock(m_mutex);
  VideoOutputPreparationResult rejected;
  rejected.status = VideoOutputPreparationStatus::INVALID_AUTHORIZATION;
  if (!scope.IsValid() || !m_candidate || m_candidate->scope != scope || !authorization.IsValid() ||
      authorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      authorization.identity.epoch != scope.sourceIdentity.epoch ||
      authorization.identity.sequence != scope.sourceIdentity.sequence ||
      authorization.identity.timelineGeneration != scope.sourceIdentity.timelineGeneration ||
      authorization.rendererGeneration != scope.rendererGeneration ||
      authorization.displayGeneration != scope.displayGeneration ||
      authorization.settingsGeneration != scope.settingsGeneration ||
      !outputEnvironment || !outputEnvironment->IsValidForDisplay(scope.displayGeneration) ||
      outputEnvironment->Identity() != scope.outputEnvironment ||
      !authorization.targetUse ||
      authorization.targetUse->targetGeneration != scope.presentationGeneration ||
      authorization.targetUse->targetIdentity != scope.presentationIdentity ||
      !m_candidate->targetFrameAuthorization ||
      m_candidate->targetFrameAuthorization->frameIdentity != authorization.identity ||
      m_candidate->targetFrameAuthorization->frameHandle != authorization.handle ||
      !IsVideoColorOutputStateValid(desiredOutput) ||
      !ExpectedVideoGuiDomainContract(desiredOutput.encoding, desiredOutput.mode) ||
      desiredOutput.encoding != scope.desiredOutputState.encoding ||
      desiredOutput.mode != scope.desiredOutputState.mode ||
      desiredOutput.renderTarget.mode != scope.desiredOutputState.renderTarget.mode ||
      desiredOutput.renderTarget.minimumLuminanceNits !=
          scope.desiredOutputState.renderTarget.minimumLuminanceNits ||
      desiredOutput.renderTarget.peakLuminanceNits !=
          scope.desiredOutputState.renderTarget.peakLuminanceNits ||
      desiredOutput.renderTarget.luminanceSource !=
          scope.desiredOutputState.renderTarget.luminanceSource ||
      desiredOutput.outputSignal.decision != scope.desiredOutputState.outputSignal.decision ||
      desiredOutput.outputSignal.equivalence != scope.desiredOutputState.outputSignal.equivalence ||
      !HasSameStaticHdrMetadata(desiredOutput.outputSignal.staticMetadata,
                                scope.desiredOutputState.outputSignal.staticMetadata))
    return rejected;
  auto prepared = m_candidate->collector.Prepare(authorization, desiredOutput,
                                                executionContextGeneration,
                                                std::move(outputEnvironment));
  if (prepared.IsValid())
    m_candidate->prepared = prepared.preparation;
  return prepared;
}

VideoOutputPreparationResult VideoOutputPreparationAuthority::PrepareCandidate(
    const CandidateFrameExecutionAuthorization& authorization,
    const OutputPresentationAuthorization& presentationAuthorization,
    const VideoOutputColorState& desiredOutput,
    uint64_t executionContextGeneration,
    std::optional<OutputEnvironmentSnapshot> outputEnvironment)
{
  std::scoped_lock lock(m_mutex);
  VideoOutputPreparationResult rejected;
  rejected.status = VideoOutputPreparationStatus::INVALID_AUTHORIZATION;
  if (!authorization.IsValid() || !m_candidate ||
      !HasSameCandidateOutputEnvironment(authorization.candidateScope, m_candidate->scope) ||
      authorization.frameIdentity.epoch != m_candidate->scope.sourceIdentity.epoch ||
      authorization.frameIdentity.timelineGeneration !=
          m_candidate->scope.sourceIdentity.timelineGeneration ||
      authorization.candidateScope.intentGeneration > m_candidate->scope.intentGeneration ||
      !m_candidate->targetFrameAuthorization ||
      *m_candidate->targetFrameAuthorization != authorization || m_candidate->correlation ||
      !presentationAuthorization.IsValid() ||
      presentationAuthorization.identity != authorization.frameIdentity ||
      presentationAuthorization.handle != authorization.frameHandle ||
      presentationAuthorization.owner != OutputAuthorizationOwner::PRESENTATION ||
      presentationAuthorization.rendererGeneration != authorization.rendererGeneration ||
      presentationAuthorization.displayGeneration != authorization.candidateScope.displayGeneration ||
      presentationAuthorization.settingsGeneration != authorization.candidateScope.settingsGeneration ||
      !presentationAuthorization.targetUse ||
      presentationAuthorization.targetUse->targetGeneration !=
          authorization.candidateScope.presentationGeneration ||
      presentationAuthorization.targetUse->targetIdentity !=
          authorization.candidateScope.presentationIdentity ||
      executionContextGeneration != authorization.candidateScope.executionContextGeneration ||
      !outputEnvironment ||
      !outputEnvironment->IsValidForDisplay(authorization.candidateScope.displayGeneration) ||
      outputEnvironment->Identity() != authorization.candidateScope.outputEnvironment ||
      !IsVideoColorOutputStateValid(desiredOutput) ||
      desiredOutput.encoding != authorization.candidateScope.desiredOutputState.encoding ||
      desiredOutput.mode != authorization.candidateScope.desiredOutputState.mode ||
      desiredOutput.renderTarget.mode !=
          authorization.candidateScope.desiredOutputState.renderTarget.mode ||
      desiredOutput.renderTarget.minimumLuminanceNits !=
          authorization.candidateScope.desiredOutputState.renderTarget.minimumLuminanceNits ||
      desiredOutput.renderTarget.peakLuminanceNits !=
          authorization.candidateScope.desiredOutputState.renderTarget.peakLuminanceNits ||
      desiredOutput.renderTarget.luminanceSource !=
          authorization.candidateScope.desiredOutputState.renderTarget.luminanceSource ||
      desiredOutput.outputSignal.decision !=
          authorization.candidateScope.desiredOutputState.outputSignal.decision ||
      desiredOutput.outputSignal.equivalence !=
          authorization.candidateScope.desiredOutputState.outputSignal.equivalence ||
      !HasSameStaticHdrMetadata(
          desiredOutput.outputSignal.staticMetadata,
          authorization.candidateScope.desiredOutputState.outputSignal.staticMetadata))
    return rejected;

  auto prepared = m_candidate->collector.Prepare(presentationAuthorization, desiredOutput,
                                                  executionContextGeneration,
                                                  std::move(outputEnvironment));
  if (prepared.IsValid())
    m_candidate->prepared = prepared.preparation;
  return prepared;
}

bool VideoOutputPreparationAuthority::BindCandidateCorrelation(
    const VideoOutputPreparationCandidateScope& scope,
    OutputTransitionCorrelation correlation)
{
  if (!correlation.IsValid())
    return false;
  std::scoped_lock lock(m_mutex);
  if (!scope.IsValid() || !m_candidate || m_candidate->scope != scope)
    return false;
  if (m_candidate->correlation)
    return *m_candidate->correlation == correlation;
  m_candidate->correlation = correlation;
  return true;
}

bool VideoOutputPreparationAuthority::BindCandidateCorrelation(
    const CandidateFrameExecutionAuthorization& authorization,
    OutputTransitionCorrelation correlation)
{
  if (!authorization.IsValid() || !correlation.IsValid())
    return false;
  std::scoped_lock lock(m_mutex);
  if (!m_candidate || !m_candidate->prepared || !m_candidate->targetFrameAuthorization ||
      *m_candidate->targetFrameAuthorization != authorization || m_candidate->correlation)
    return m_candidate && m_candidate->prepared && m_candidate->targetFrameAuthorization &&
           *m_candidate->targetFrameAuthorization == authorization && m_candidate->correlation &&
           *m_candidate->correlation == correlation;
  m_candidate->correlation = correlation;
  return true;
}

std::optional<OutputTransitionCorrelation> VideoOutputPreparationAuthority::CandidateCorrelation(
    const VideoOutputPreparationCandidateScope& scope) const
{
  std::scoped_lock lock(m_mutex);
  if (!scope.IsValid() || !m_candidate || m_candidate->scope != scope)
    return std::nullopt;
  return m_candidate->correlation;
}

std::optional<OutputTransitionCorrelation> VideoOutputPreparationAuthority::CandidateCorrelation(
    const CandidateFrameExecutionAuthorization& authorization) const
{
  std::scoped_lock lock(m_mutex);
  if (!authorization.IsValid() || !m_candidate || !m_candidate->prepared ||
      !m_candidate->targetFrameAuthorization ||
      *m_candidate->targetFrameAuthorization != authorization)
    return std::nullopt;
  return m_candidate->correlation;
}

std::optional<CandidateFrameExecutionAuthorization>
VideoOutputPreparationAuthority::PreparedCandidateFrameAuthorization() const
{
  std::scoped_lock lock(m_mutex);
  return m_candidate && m_candidate->prepared ? m_candidate->targetFrameAuthorization
                                               : std::nullopt;
}

std::optional<VideoOutputAdapterPreparation>
VideoOutputPreparationAuthority::PromoteCandidateToActive(
    const VideoOutputPreparationCandidateScope& scope,
    OutputTransitionCorrelation correlation)
{
  std::scoped_lock lock(m_mutex);
  if (!scope.IsValid() || !correlation.IsValid() || !m_candidate ||
      m_candidate->scope != scope || !m_candidate->correlation ||
      *m_candidate->correlation != correlation || !m_candidate->prepared)
    return std::nullopt;
  const auto preparation = m_candidate->prepared;
  m_collector = std::move(m_candidate->collector);
  m_candidate.reset();
  return preparation;
}

std::optional<VideoOutputAdapterPreparation>
VideoOutputPreparationAuthority::PromoteCandidateToActive(
    const CandidateFrameExecutionAuthorization& authorization,
    OutputTransitionCorrelation correlation)
{
  std::scoped_lock lock(m_mutex);
  if (!authorization.IsValid() || !correlation.IsValid() || !m_candidate ||
      !m_candidate->prepared || !m_candidate->targetFrameAuthorization ||
      *m_candidate->targetFrameAuthorization != authorization || !m_candidate->correlation ||
      *m_candidate->correlation != correlation || !m_candidate->prepared)
    return std::nullopt;
  const auto preparation = m_candidate->prepared;
  m_collector = std::move(m_candidate->collector);
  m_candidate.reset();
  return preparation;
}

bool VideoOutputPreparationAuthority::RevokeCandidate(
    const VideoOutputPreparationCandidateScope& scope) noexcept
{
  std::scoped_lock lock(m_mutex);
  if (!scope.IsValid() || !m_candidate || m_candidate->scope != scope)
    return false;
  m_candidate.reset();
  return true;
}

void VideoOutputPreparationAuthority::ResetQualification()
{
  std::scoped_lock lock(m_mutex);
  if (m_qualificationGeneration == std::numeric_limits<uint64_t>::max())
    throw std::overflow_error("output preparation qualification generation exhausted");
  ++m_qualificationGeneration;
  m_collector = {};
  m_candidate.reset();
}

} // namespace KODI::VIDEO
