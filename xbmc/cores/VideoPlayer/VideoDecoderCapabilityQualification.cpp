/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoDecoderCapabilityQualification.h"

#include <algorithm>
#include <array>
#include <type_traits>

namespace KODI::VIDEO::SELECTION
{
namespace
{
bool IsDecoderBackend(StartupDecodeOverride backend)
{
  return backend == StartupDecodeOverride::VULKAN || backend == StartupDecodeOverride::VAAPI ||
         backend == StartupDecodeOverride::SOFTWARE;
}

CapabilityState FactState(const CapabilityEvidence& evidence)
{
  switch (evidence.requirement)
  {
    case EvidenceRequirement::REQUIRED:
      return evidence.state;
    case EvidenceRequirement::NOT_REQUIRED:
    case EvidenceRequirement::OPTIONAL_UNOBSERVED:
      return CapabilityState::QUALIFIED;
    case EvidenceRequirement::UNKNOWN_MANDATORY:
      return CapabilityState::UNKNOWN;
  }
  return CapabilityState::UNKNOWN;
}

CapabilityState FeatureState(const StreamFeatureEvidence& evidence)
{
  switch (evidence.requirement)
  {
    case EvidenceRequirement::REQUIRED:
      return evidence.preservation;
    case EvidenceRequirement::NOT_REQUIRED:
    case EvidenceRequirement::OPTIONAL_UNOBSERVED:
      return CapabilityState::QUALIFIED;
    case EvidenceRequirement::UNKNOWN_MANDATORY:
      return CapabilityState::UNKNOWN;
  }
  return CapabilityState::UNKNOWN;
}

CapabilityState FirstFailure(std::initializer_list<CapabilityState> facts)
{
  CapabilityState firstFailure = CapabilityState::QUALIFIED;
  bool foundFailure = false;
  for (const auto fact : facts)
  {
    if (fact == CapabilityState::QUALIFIED)
      continue;
    // Report a stable substantive rejection ahead of a temporary fact when another mandatory
    // requirement already proves the candidate unusable for this stream.
    if (fact != CapabilityState::TEMPORARILY_UNAVAILABLE)
      return fact;
    if (!foundFailure)
    {
      firstFailure = fact;
      foundFailure = true;
    }
  }
  return foundFailure ? firstFailure : CapabilityState::QUALIFIED;
}

RejectionReason ToReason(CapabilityState state)
{
  switch (state)
  {
    case CapabilityState::UNKNOWN:
    case CapabilityState::NOT_REQUIRED:
    case CapabilityState::SHARED_PATH_AVAILABLE:
    case CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING:
      return RejectionReason::UNKNOWN_QUALIFICATION;
    case CapabilityState::NOT_COMPILED:
      return RejectionReason::BACKEND_NOT_COMPILED;
    case CapabilityState::UNAVAILABLE:
      return RejectionReason::BACKEND_UNAVAILABLE;
    case CapabilityState::UNQUALIFIED:
      return RejectionReason::QUALIFICATION_FAILED;
    case CapabilityState::BACKEND_IDENTITY_MISMATCH:
      return RejectionReason::BACKEND_IDENTITY_MISMATCH;
    case CapabilityState::SOFTWARE_IMPLEMENTATION:
      return RejectionReason::SOFTWARE_RENDERING_ONLY;
    case CapabilityState::RENDERER_INCOMPATIBLE:
      return RejectionReason::RENDERER_DECODER_INCOMPATIBLE;
    case CapabilityState::STREAM_REQUIREMENTS_UNSUPPORTED:
      return RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED;
    case CapabilityState::RESOURCE_INCOMPATIBLE:
      return RejectionReason::RESOURCE_INCOMPATIBLE;
    case CapabilityState::PROCESSING_REQUIREMENTS_UNSUPPORTED:
      return RejectionReason::PROCESSING_REQUIREMENTS_UNSUPPORTED;
    case CapabilityState::TEMPORARILY_UNAVAILABLE:
      return RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE;
    case CapabilityState::QUALIFIED:
      return RejectionReason::NONE;
  }
  return RejectionReason::UNKNOWN_QUALIFICATION;
}

CapabilityState DecoderState(const DecoderBackendEvidence& evidence)
{
  const auto& processing = evidence.streamProcessing;
  std::initializer_list<CapabilityState> requiredFacts{
      FactState(evidence.compiledAndRegistered),
      FactState(evidence.operationalAvailability),
      FactState(evidence.codecProfile),
      FactState(evidence.chromaAndBitDepth),
      FactState(evidence.streamDimensions),
      FactState(evidence.streamPixelFormat),
      FactState(evidence.decoderOutputResource),
      FactState(evidence.mandatoryProcessing),
      FeatureState(processing.staticColourMetadata),
      FeatureState(processing.dynamicMetadata),
      FeatureState(processing.dolbyVisionBaseLayer),
      FeatureState(processing.dolbyVisionRpu),
      FeatureState(processing.dolbyVisionEnhancementLayer),
      FeatureState(processing.deinterlacing)};

  if (evidence.backend == StartupDecodeOverride::VULKAN)
  {
    const std::array<CapabilityState, 3> vulkanFacts{FirstFailure(requiredFacts),
                                                     FactState(evidence.requiredExtensions),
                                                     FactState(evidence.decodeQueueOperation)};
    return FirstFailure({vulkanFacts[0], vulkanFacts[1], vulkanFacts[2],
                         FactState(evidence.ffmpegHardwareConfiguration)});
  }
  return FirstFailure(requiredFacts);
}

CapabilityState RendererCompatibility(const DecoderBackendEvidence& evidence,
                                      const ActiveRendererIdentity& activeRenderer)
{
  if (evidence.backend == StartupDecodeOverride::VULKAN &&
      activeRenderer.backend == RenderBackend::OPENGL)
  {
    return CapabilityState::RENDERER_INCOMPATIBLE;
  }

  const auto& resourceEvidence = activeRenderer.backend == RenderBackend::VULKAN
                                     ? evidence.vulkanRenderer
                                     : evidence.openGlRenderer;
  if (!activeRenderer.executionContext || !activeRenderer.executionContext->IsValid() ||
      !resourceEvidence.executionContext || !resourceEvidence.executionContext->IsValid())
  {
    return CapabilityState::UNKNOWN;
  }
  if (*resourceEvidence.executionContext != *activeRenderer.executionContext)
    return CapabilityState::RESOURCE_INCOMPATIBLE;
  const auto resources = FirstFailure({FactState(resourceEvidence.resourceConsumption),
                                       evidence.backend == StartupDecodeOverride::VAAPI
                                           ? FactState(resourceEvidence.formatModifierCompatibility)
                                           : CapabilityState::QUALIFIED});
  if (resources != CapabilityState::QUALIFIED)
    return resources;

  if (evidence.backend == StartupDecodeOverride::VULKAN)
  {
    if (!evidence.decoderExecutionContext || !evidence.decoderExecutionContext->IsValid())
    {
      return CapabilityState::UNKNOWN;
    }
    if (*activeRenderer.executionContext != *evidence.decoderExecutionContext)
      return CapabilityState::BACKEND_IDENTITY_MISMATCH;
  }
  else if (evidence.backend == StartupDecodeOverride::VAAPI)
  {
    if (!evidence.decoderDevice.IsValid())
    {
      return CapabilityState::UNKNOWN;
    }
    if (evidence.decoderDevice != activeRenderer.executionContext->physicalDevice)
    {
      const auto& transferEvidence = resourceEvidence.crossDeviceTransfer;
      if (transferEvidence.requirement == EvidenceRequirement::NOT_REQUIRED)
        return CapabilityState::RESOURCE_INCOMPATIBLE;
      const auto transfer = FactState(transferEvidence);
      if (transfer != CapabilityState::QUALIFIED)
        return transfer == CapabilityState::UNKNOWN ||
                       transfer == CapabilityState::TEMPORARILY_UNAVAILABLE
                   ? transfer
                   : CapabilityState::RESOURCE_INCOMPATIBLE;
    }
  }
  else if (evidence.backend != StartupDecodeOverride::SOFTWARE)
  {
    return CapabilityState::UNQUALIFIED;
  }

  return CapabilityState::QUALIFIED;
}

KODI::RENDERING::GraphicsBackendType BackendType(RenderBackend backend)
{
  switch (backend)
  {
    case RenderBackend::OPENGL:
      return KODI::RENDERING::GraphicsBackendType::OPENGL;
    case RenderBackend::VULKAN:
      return KODI::RENDERING::GraphicsBackendType::VULKAN;
    case RenderBackend::UNKNOWN:
      return KODI::RENDERING::GraphicsBackendType::UNKNOWN;
  }
  return KODI::RENDERING::GraphicsBackendType::UNKNOWN;
}

RejectionReason ValidateActiveRenderer(const RendererSelectionResult& rendererSelection,
                                       const ActiveRendererIdentity& activeRenderer)
{
  if (!activeRenderer.committed)
    return RejectionReason::RENDERER_NOT_RESOLVED;
  if (activeRenderer.backend != RenderBackend::OPENGL &&
      activeRenderer.backend != RenderBackend::VULKAN)
  {
    return RejectionReason::INVALID_BACKEND;
  }
  if (!rendererSelection.requestValid || !rendererSelection.requestCanBeSatisfied ||
      std::find(rendererSelection.orderedEligibleCandidates.begin(),
                rendererSelection.orderedEligibleCandidates.end(),
                activeRenderer.backend) == rendererSelection.orderedEligibleCandidates.end())
  {
    return RejectionReason::RENDERER_NOT_RESOLVED;
  }
  if (activeRenderer.executionContext &&
      (!activeRenderer.executionContext->IsValid() ||
       activeRenderer.executionContext->backendType != BackendType(activeRenderer.backend)))
  {
    return RejectionReason::BACKEND_IDENTITY_MISMATCH;
  }
  return RejectionReason::NONE;
}

} // namespace

bool ExactRendererResourceEvidence::IsQualifiedFor(
    const KODI::RENDERING::GraphicsExecutionContextIdentity& context,
    uint64_t graphGeneration) const noexcept
{
  return preparation.IsValid() && preparation.executionContext == context &&
         preparation.graphGeneration == graphGeneration &&
         renderer.executionContext == context &&
         renderer.resourceConsumption.requirement == EvidenceRequirement::REQUIRED &&
         renderer.resourceConsumption.state == CapabilityState::QUALIFIED;
}

ExactRendererResourceEvidence MakeExactRendererResourceEvidence(
    const KODI::VIDEO::LIBPLACEBO::LibplaceboResourcePreparationEvidence& imported,
    const KODI::RENDERING::GraphicsExecutionContextIdentity& expectedContext,
    uint64_t expectedGraphGeneration)
{
  ExactRendererResourceEvidence result;
  result.preparation = imported.identity;
  if (!imported.IsQualified() || !expectedContext.IsValid() || expectedGraphGeneration == 0 ||
      imported.identity.executionContext != expectedContext ||
      imported.identity.graphGeneration != expectedGraphGeneration)
  {
    return result;
  }

  using KODI::VIDEO::LIBPLACEBO::LibplaceboFrameImporterKind;
  const bool externalResource = imported.importer == LibplaceboFrameImporterKind::VAAPI ||
                                imported.importer == LibplaceboFrameImporterKind::EXTERNAL_IMAGE;
  if (externalResource &&
      (!imported.externalLayout ||
       !imported.externalLayout->IsStructurallyValid(imported.importedLayout->planes.size())))
  {
    return result;
  }

  result.renderer.executionContext = expectedContext;
  result.renderer.resourceConsumption = CapabilityEvidence::Qualified();
  result.renderer.formatModifierCompatibility =
      externalResource ? CapabilityEvidence::Qualified() : CapabilityEvidence::NotRequired();
  result.renderer.crossDeviceTransfer =
      externalResource ? CapabilityEvidence::Qualified() : CapabilityEvidence::NotRequired();
  return result;
}

DecoderCapabilityQualificationResult QualifyDecoderCapabilities(
    const RendererSelectionResult& rendererSelection,
    const ActiveRendererIdentity& activeRenderer,
    const std::vector<DecoderBackendEvidence>& evidence)
{
  DecoderCapabilityQualificationResult result;
  result.activeRenderer = activeRenderer.backend;
  result.rendererRejection = ValidateActiveRenderer(rendererSelection, activeRenderer);
  result.activeRendererValid = result.rendererRejection == RejectionReason::NONE;

  std::vector<const DecoderBackendEvidence*> orderedEvidence;
  orderedEvidence.reserve(evidence.size());
  for (const auto& candidate : evidence)
    orderedEvidence.emplace_back(&candidate);
  std::sort(orderedEvidence.begin(), orderedEvidence.end(),
            [](const auto* lhs, const auto* rhs)
            {
              return static_cast<std::underlying_type_t<StartupDecodeOverride>>(lhs->backend) <
                     static_cast<std::underlying_type_t<StartupDecodeOverride>>(rhs->backend);
            });

  constexpr std::array decoderBackends{StartupDecodeOverride::SOFTWARE,
                                       StartupDecodeOverride::VAAPI, StartupDecodeOverride::VULKAN};
  for (const auto backend : decoderBackends)
  {
    std::vector<const DecoderBackendEvidence*> matching;
    for (const auto* candidate : orderedEvidence)
    {
      if (candidate->backend == backend)
        matching.emplace_back(candidate);
    }

    if (matching.empty())
    {
      result.capabilities.push_back(
          {backend, CapabilityState::UNKNOWN, CapabilityState::UNKNOWN, CapabilityState::UNKNOWN});
      result.decisions.push_back(
          {backend, false, CapabilityState::UNKNOWN, CapabilityState::UNKNOWN,
           result.activeRendererValid ? RejectionReason::UNKNOWN_QUALIFICATION
                                      : result.rendererRejection,
           DecoderBackendEvidence::AdmissionOutcome::NOT_ATTEMPTED});
      continue;
    }

    if (matching.size() > 1)
    {
      // Preserve duplicate identity for C1's duplicate check; never merge conflicting evidence.
      for (std::size_t index = 0; index < matching.size(); ++index)
      {
        result.capabilities.push_back({backend, CapabilityState::UNKNOWN, CapabilityState::UNKNOWN,
                                       CapabilityState::UNKNOWN});
      }
      result.decisions.push_back({backend, false, CapabilityState::UNKNOWN,
                                  CapabilityState::UNKNOWN, RejectionReason::DUPLICATE_CAPABILITY,
                                  DecoderBackendEvidence::AdmissionOutcome::NOT_ATTEMPTED});
      continue;
    }

    const auto& candidate = *matching.front();
    const auto decoderState = DecoderState(candidate);
    const auto vulkanCompatibility =
        result.activeRendererValid && activeRenderer.backend == RenderBackend::VULKAN
            ? RendererCompatibility(candidate, activeRenderer)
            : CapabilityState::UNKNOWN;
    const auto openGlCompatibility =
        result.activeRendererValid && activeRenderer.backend == RenderBackend::OPENGL
            ? RendererCompatibility(candidate, activeRenderer)
            : CapabilityState::UNKNOWN;
    result.capabilities.push_back(
        {backend, decoderState, vulkanCompatibility, openGlCompatibility});

    const auto activeCompatibility = result.activeRendererValid
                                         ? activeRenderer.backend == RenderBackend::VULKAN
                                               ? vulkanCompatibility
                                               : openGlCompatibility
                                         : CapabilityState::UNKNOWN;
    const auto rejection = !result.activeRendererValid                  ? result.rendererRejection
                           : decoderState != CapabilityState::QUALIFIED ? ToReason(decoderState)
                           : activeCompatibility != CapabilityState::QUALIFIED
                               ? ToReason(activeCompatibility)
                               : RejectionReason::NONE;
    result.decisions.push_back({backend,
                                result.activeRendererValid &&
                                    decoderState == CapabilityState::QUALIFIED &&
                                    activeCompatibility == CapabilityState::QUALIFIED,
                                decoderState, activeCompatibility, rejection, candidate.admission});
  }

  // Unknown backend values remain visible and fail closed. Sort output by enum identity so input
  // and registration order never determine candidate facts or diagnostics.
  for (const auto* candidate : orderedEvidence)
  {
    if (IsDecoderBackend(candidate->backend))
      continue;
    result.capabilities.push_back({candidate->backend, CapabilityState::UNKNOWN,
                                   CapabilityState::UNKNOWN, CapabilityState::UNKNOWN});
    result.decisions.push_back({candidate->backend, false, CapabilityState::UNKNOWN,
                                CapabilityState::UNKNOWN, RejectionReason::INVALID_BACKEND,
                                DecoderBackendEvidence::AdmissionOutcome::NOT_ATTEMPTED});
  }

  return result;
}

DecoderCapabilityQualificationResult QualifyDecoderCapabilities(
    const RendererSelectionResult& rendererSelection,
    const KODI::RENDERING::CGraphicsSessionAuthority& graphicsSession,
    const std::vector<DecoderBackendEvidence>& evidence)
{
  auto session = graphicsSession.Snapshot();
  if (!session)
  {
    ActiveRendererIdentity missing;
    auto result = QualifyDecoderCapabilities(rendererSelection, missing, evidence);
    result.rendererRejection = RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED;
    for (auto& decision : result.decisions)
      if (!decision.eligibleForActiveRenderer)
        decision.rejection = result.rendererRejection;
    return result;
  }

  ActiveRendererIdentity active{session->Backend(), true, session->ExecutionContext()};
  auto result = QualifyDecoderCapabilities(rendererSelection, active, evidence);
  if (!graphicsSession.IsCurrent(*session))
  {
    ActiveRendererIdentity stale;
    result = QualifyDecoderCapabilities(rendererSelection, stale, evidence);
    result.rendererRejection = RejectionReason::GRAPHICS_SESSION_STALE;
    for (auto& decision : result.decisions)
      if (!decision.eligibleForActiveRenderer)
        decision.rejection = result.rendererRejection;
  }
  return result;
}

} // namespace KODI::VIDEO::SELECTION
