/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoColorSemanticCandidate.h"

#include "VideoColorPolicy.h"

#include <fmt/format.h>

namespace KODI::VIDEO
{
namespace
{
const char* Decision(OutputStaticMetadataDecision value)
{
  switch (value)
  {
    case OutputStaticMetadataDecision::PRESERVE_EQUIVALENT_SOURCE:
      return "PRESERVE_EQUIVALENT_SOURCE";
    case OutputStaticMetadataDecision::DERIVE:
      return "DERIVE";
    case OutputStaticMetadataDecision::OMIT:
      return "OMITTED_BY_POLICY";
  }
  return "UNKNOWN";
}

const char* Disposition(PolicyDisposition value)
{
  switch (value)
  {
    case PolicyDisposition::SUPPORTED: return "SUPPORTED";
    case PolicyDisposition::SAFE_FALLBACK: return "SAFE_FALLBACK";
    case PolicyDisposition::UNSUPPORTED: return "UNSUPPORTED";
    case PolicyDisposition::INVALID_INPUT: return "INVALID_INPUT";
  }
  return "UNKNOWN";
}

const char* Execution(ColorExecutionDisposition value)
{
  switch (value)
  {
    case ColorExecutionDisposition::DIRECT: return "DIRECT";
    case ColorExecutionDisposition::QUALIFIED: return "QUALIFIED";
    case ColorExecutionDisposition::SAFE_FALLBACK: return "SAFE_FALLBACK";
    case ColorExecutionDisposition::REJECT: return "REJECT";
  }
  return "UNKNOWN";
}

std::string StaticMetadata(const VideoStaticHdrMetadata& metadata)
{
  const std::string mastering =
      metadata.masteringDisplay && metadata.masteringDisplay->luminance
          ? fmt::format("PRESENT(min={}/{},max={}/{})",
                        metadata.masteringDisplay->luminance->minimum.numerator,
                        metadata.masteringDisplay->luminance->minimum.denominator,
                        metadata.masteringDisplay->luminance->maximum.numerator,
                        metadata.masteringDisplay->luminance->maximum.denominator)
          : metadata.masteringDisplay ? "PRESENT(luminance=ABSENT)" : "ABSENT";
  const std::string contentLight =
      metadata.contentLight
          ? fmt::format("PRESENT(maxCll={},maxFall={})", metadata.contentLight->maxCll,
                        metadata.contentLight->maxFall)
          : "ABSENT";
  return fmt::format("mastering={},contentLight={}", mastering, contentLight);
}

bool IsQualifiedTransport(ColorPolicyTransportStatus status)
{
  return status == ColorPolicyTransportStatus::VALID_QUALIFIED ||
         status == ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_QUALIFIED;
}
} // namespace

VideoColorSemanticCandidate BuildVideoColorSemanticCandidate(
    const VideoPictureIdentity& identity,
    const RenderFrameHandle& handle,
    const VideoSourceColorState& source,
    const VideoColorPolicySnapshots& publishedSnapshots,
    const VideoColorPolicyResult& policy,
    uint64_t currentTimelineGeneration)
{
  VideoColorSemanticCandidate candidate;
  candidate.identity = identity;
  candidate.handle = handle;
  candidate.source = {source.classification,
                      source.encoding,
                      source.encodingProvenance,
                      source.staticMetadata,
                      source.dynamicMetadata.hdr10Plus.status,
                      source.dynamicMetadata.dolbyVisionRpu.status,
                      source.dolbyVisionReshape.status,
                      source.dolbyVisionSignal,
                      source.dolbyVision ? std::optional<uint8_t>{source.dolbyVision->profile}
                                           : std::nullopt};
  candidate.display = publishedSnapshots.display;
  candidate.policy = policy;

  const auto transport = ValidateColorPolicyTransport(source, policy);
  candidate.qualifiedRequestPresent = IsQualifiedTransport(transport);
  candidate.qualifiedRequestValid = candidate.qualifiedRequestPresent;

  if (!identity.IsPresentationAdmissible() || identity.timelineGeneration != currentTimelineGeneration ||
      !handle.HasGeneration() || !publishedSnapshots.HasValidGenerations() ||
      policy.rendererGeneration != publishedSnapshots.renderer.generation ||
      policy.displayGeneration != publishedSnapshots.display.generation ||
      policy.settingsGeneration != publishedSnapshots.settings.generation ||
      transport == ColorPolicyTransportStatus::VALID_REJECT ||
      (!candidate.qualifiedRequestPresent &&
       transport != ColorPolicyTransportStatus::VALID_DIRECT &&
       transport != ColorPolicyTransportStatus::VALID_SAFE_FALLBACK_DIRECT))
  {
    return candidate;
  }

  candidate.status = VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE;
  return candidate;
}

bool HasSameVideoColorSemanticCandidate(const VideoColorSemanticCandidate& left,
                                        const VideoColorSemanticCandidate& right)
{
  return left.status == right.status && left.identity.epoch == right.identity.epoch &&
         left.identity.timelineGeneration == right.identity.timelineGeneration &&
         left.source.classification == right.source.classification &&
         HasSameSourceColorEncoding(left.source.encoding, right.source.encoding) &&
         HasSameStaticHdrMetadata(left.source.staticMetadata, right.source.staticMetadata) &&
         left.source.hdr10Plus == right.source.hdr10Plus &&
         left.source.dolbyVisionRpu == right.source.dolbyVisionRpu &&
         left.source.dolbyVisionReshape == right.source.dolbyVisionReshape &&
         HasSameDolbyVisionSignalMetadata(left.source.dolbyVisionSignal,
                                          right.source.dolbyVisionSignal) &&
         left.source.dolbyVisionProfile == right.source.dolbyVisionProfile &&
         HasSameDisplayColorCapabilities(left.display, right.display) &&
         left.policy.rendererGeneration == right.policy.rendererGeneration &&
         left.policy.displayGeneration == right.policy.displayGeneration &&
         left.policy.settingsGeneration == right.policy.settingsGeneration &&
         left.policy.disposition == right.policy.disposition &&
         left.policy.execution == right.policy.execution &&
         left.policy.safeFallbackExecution == right.policy.safeFallbackExecution &&
         left.policy.reason == right.policy.reason &&
         left.policy.processing.path == right.policy.processing.path &&
         left.policy.processing.dolbyVisionReshape == right.policy.processing.dolbyVisionReshape &&
         left.policy.processing.toneMap == right.policy.processing.toneMap &&
         left.policy.processing.dynamicMetadata == right.policy.processing.dynamicMetadata &&
         left.policy.desiredOutput.encoding == right.policy.desiredOutput.encoding &&
         left.policy.desiredOutput.mode == right.policy.desiredOutput.mode &&
         left.policy.desiredOutput.outputSignal.decision ==
             right.policy.desiredOutput.outputSignal.decision &&
         left.policy.desiredOutput.outputSignal.equivalence ==
             right.policy.desiredOutput.outputSignal.equivalence &&
         HasSameStaticHdrMetadata(left.policy.desiredOutput.outputSignal.staticMetadata,
                                  right.policy.desiredOutput.outputSignal.staticMetadata);
}

std::string ToString(const VideoColorSemanticCandidate& candidate)
{
  const auto& source = candidate.source;
  const auto& display = candidate.display;
  const auto& policy = candidate.policy;
  const auto& target = policy.desiredOutput.renderTarget;
  const auto& signal = policy.desiredOutput.outputSignal;
  return fmt::format(
      "COLOR-SEMANTIC-SNAPSHOT state={} identity={}:{}:{} handle={} "
      "SOURCE[classification={} primaries={}({}) transfer={}({}) matrix={}({}) range={}({}) "
      "staticMetadata=[{}] "
      "hdr10Plus={} dolbyVisionRpu={} dvProfile={} reshape={}] "
      "DISPLAY[valid={} generation={} hdrRoute={} pqCapability={} compositorHdrWitness={} hlg={} hdr10Plus={} dv={} min={} peak={}] "
      "POLICY[disposition={} execution={} fallback={} reason={} path={} reshape={} toneMap={} "
      "dynamic={} requestPresent={} requestValid={} generations={}/{}/{}] "
      "RENDER_TARGET[encoding={} mode={} min={} peak={} luminanceSource={}] "
      "OUTPUT_SIGNAL[decision={} equivalence={} staticMetadata=[{}]]",
      candidate.status == VideoColorSemanticCandidateStatus::QUALIFIED_CANDIDATE
          ? "QUALIFIED_CANDIDATE"
          : "REJECTED_STALE_CANDIDATE",
      candidate.identity.epoch, candidate.identity.sequence, candidate.identity.timelineGeneration,
      candidate.handle.ToString(), ToString(source.classification),
      static_cast<int>(source.encoding.primaries), ToString(source.encodingProvenance.primaries),
      static_cast<int>(source.encoding.transfer), ToString(source.encodingProvenance.transfer),
      static_cast<int>(source.encoding.matrix), ToString(source.encodingProvenance.matrix),
      static_cast<int>(source.encoding.range), ToString(source.encodingProvenance.range),
      StaticMetadata(source.staticMetadata), ToString(source.hdr10Plus),
      ToString(source.dolbyVisionRpu),
      source.dolbyVisionProfile ? fmt::format("PRESENT({})", *source.dolbyVisionProfile) : "ABSENT",
      static_cast<int>(source.dolbyVisionReshape), display.generation != 0, display.generation,
      display.hdrOutputRouteEnabled, display.pqBt2020,
      display.compositorOutputHdrState
          ? (*display.compositorOutputHdrState ? "WITNESS_HDR" : "WITNESS_SDR")
          : "WITNESS_UNKNOWN",
      static_cast<int>(display.hlg), display.hdr10Plus,
      display.nativeDolbyVision,
      display.minimumLuminanceNits ? fmt::format("PRESENT({})", *display.minimumLuminanceNits)
                                   : "ABSENT",
      display.peakLuminanceNits ? fmt::format("PRESENT({})", *display.peakLuminanceNits) : "ABSENT",
      Disposition(policy.disposition), Execution(policy.execution),
      static_cast<int>(policy.safeFallbackExecution), static_cast<int>(policy.reason),
      static_cast<int>(policy.processing.path), static_cast<int>(policy.processing.dolbyVisionReshape),
      static_cast<int>(policy.processing.toneMap),
      static_cast<int>(policy.processing.dynamicMetadata), candidate.qualifiedRequestPresent,
      candidate.qualifiedRequestValid, policy.rendererGeneration, policy.displayGeneration,
      policy.settingsGeneration, static_cast<int>(policy.desiredOutput.encoding),
      static_cast<int>(policy.desiredOutput.mode),
      target.minimumLuminanceNits ? fmt::format("PRESENT({})", *target.minimumLuminanceNits)
                                  : "ABSENT",
      target.peakLuminanceNits ? fmt::format("PRESENT({})", *target.peakLuminanceNits) : "ABSENT",
      static_cast<int>(target.luminanceSource), Decision(signal.decision),
      static_cast<int>(signal.equivalence), StaticMetadata(signal.staticMetadata));
}

} // namespace KODI::VIDEO
