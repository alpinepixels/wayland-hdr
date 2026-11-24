/*
 *  Copyright (C) 2026 Team Kodi
 *  SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "VideoSelectionPolicy.h"

#include <algorithm>
#include <array>
#include <span>
#include <type_traits>

namespace KODI::VIDEO::SELECTION
{
namespace
{
template<typename Backend>
struct Assessment
{
  bool present{false};
  bool duplicate{false};
  CapabilityState state{CapabilityState::UNKNOWN};
};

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

template<typename Backend, typename Candidate, typename GetBackend, typename GetState>
Assessment<Backend> FindAssessment(const std::vector<Candidate>& capabilities,
                                   Backend backend,
                                   GetBackend getBackend,
                                   GetState getState)
{
  Assessment<Backend> result;
  for (const auto& capability : capabilities)
  {
    if (getBackend(capability) != backend)
      continue;
    if (result.present)
    {
      result.duplicate = true;
      continue;
    }
    result.present = true;
    result.state = getState(capability);
  }
  return result;
}

template<typename Backend>
RejectionReason AssessmentReason(const Assessment<Backend>& assessment)
{
  if (assessment.duplicate)
    return RejectionReason::DUPLICATE_CAPABILITY;
  return ToReason(assessment.state);
}

bool IsValid(StartupRendererOverride requested)
{
  switch (requested)
  {
    case StartupRendererOverride::AUTO:
    case StartupRendererOverride::GL:
    case StartupRendererOverride::VULKAN:
      return true;
  }
  return false;
}

bool IsValid(StartupDecodeOverride requested)
{
  switch (requested)
  {
    case StartupDecodeOverride::AUTO:
    case StartupDecodeOverride::SOFTWARE:
    case StartupDecodeOverride::VAAPI:
    case StartupDecodeOverride::VULKAN:
      return true;
  }
  return false;
}

bool IsValid(RenderBackend renderer)
{
  return renderer == RenderBackend::OPENGL || renderer == RenderBackend::VULKAN;
}

bool IsValidDecoderBackend(StartupDecodeOverride backend)
{
  return backend == StartupDecodeOverride::SOFTWARE || backend == StartupDecodeOverride::VAAPI ||
         backend == StartupDecodeOverride::VULKAN;
}

constexpr std::array<RenderBackend, 2> RENDERER_ORDER{RenderBackend::VULKAN, RenderBackend::OPENGL};
constexpr std::array<StartupDecodeOverride, 3> VULKAN_DECODER_ORDER{
    StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI, StartupDecodeOverride::SOFTWARE};
constexpr std::array<StartupDecodeOverride, 2> OPENGL_DECODER_ORDER{
    StartupDecodeOverride::VAAPI, StartupDecodeOverride::SOFTWARE};
constexpr std::array<StartupDecodeOverride, 3> ALL_DECODERS{
    StartupDecodeOverride::VULKAN, StartupDecodeOverride::VAAPI, StartupDecodeOverride::SOFTWARE};

std::span<const StartupDecodeOverride> DecoderOrderFor(RenderBackend renderer)
{
  return renderer == RenderBackend::VULKAN ? std::span<const StartupDecodeOverride>{VULKAN_DECODER_ORDER}
                                           : std::span<const StartupDecodeOverride>{OPENGL_DECODER_ORDER};
}

CapabilityState CompatibilityFor(const DecoderCapability& capability, RenderBackend renderer)
{
  return renderer == RenderBackend::VULKAN ? capability.vulkanRendererCompatibility
                                           : capability.openGlRendererCompatibility;
}

} // namespace

RendererSelectionResult ResolveRendererSelection(
    StartupRendererOverride requested, const std::vector<RendererCapability>& capabilities)
{
  RendererSelectionResult result;
  result.requested = requested;
  if (!IsValid(requested))
  {
    result.requestValid = false;
    result.requestRejection = RejectionReason::INVALID_PREFERENCE;
    return result;
  }

  const bool automatic = requested == StartupRendererOverride::AUTO;
  const RenderBackend preferred =
      requested == StartupRendererOverride::VULKAN ? RenderBackend::VULKAN : RenderBackend::OPENGL;
  const RenderBackend topRanked = automatic ? RenderBackend::VULKAN : preferred;
  const auto allowed = [automatic, preferred](RenderBackend backend)
  { return automatic || backend == preferred; };

  for (const auto backend : RENDERER_ORDER)
  {
    const auto assessment = FindAssessment(
        capabilities, backend, [](const RendererCapability& c) { return c.backend; },
        [](const RendererCapability& c) { return c.state; });
    RejectionReason reason;
    if (!allowed(backend))
      reason = RejectionReason::NOT_REQUESTED;
    else
      reason = AssessmentReason(assessment);

    const bool eligible =
        allowed(backend) && !assessment.duplicate && assessment.state == CapabilityState::QUALIFIED;
    result.decisions.push_back({backend, eligible, eligible ? RejectionReason::NONE : reason});
    if (eligible)
      result.orderedEligibleCandidates.push_back(backend);
    if (backend == topRanked && reason == RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE)
      result.preferredCandidateTemporarilyUnavailable = true;
  }

  // Preserve invalid or unknown capability identities in diagnostics, in a stable order.
  std::vector<RenderBackend> invalidBackends;
  for (const auto& capability : capabilities)
  {
    if (capability.backend != RenderBackend::VULKAN && capability.backend != RenderBackend::OPENGL)
      invalidBackends.push_back(capability.backend);
  }
  std::sort(invalidBackends.begin(), invalidBackends.end(),
            [](auto lhs, auto rhs)
            {
              return static_cast<std::underlying_type_t<RenderBackend>>(lhs) <
                     static_cast<std::underlying_type_t<RenderBackend>>(rhs);
            });
  for (const auto backend : invalidBackends)
    result.decisions.push_back({backend, false, RejectionReason::INVALID_BACKEND});

  result.requestCanBeSatisfied = !result.orderedEligibleCandidates.empty();
  if (!result.requestCanBeSatisfied)
  {
    const auto requestedDecision =
        std::find_if(result.decisions.begin(), result.decisions.end(),
                     [topRanked](const auto& decision) { return decision.backend == topRanked; });
    result.requestRejection = requestedDecision == result.decisions.end()
                                  ? RejectionReason::UNKNOWN_QUALIFICATION
                                  : requestedDecision->reason;
  }
  return result;
}

std::vector<RenderBackend> GetRendererStartupAttemptOrder(StartupRendererOverride requested)
{
  if (!IsValid(requested))
    return {};
  if (requested == StartupRendererOverride::VULKAN)
    return {RenderBackend::VULKAN};
  if (requested == StartupRendererOverride::GL)
    return {RenderBackend::OPENGL};
  return std::vector<RenderBackend>(RENDERER_ORDER.begin(), RENDERER_ORDER.end());
}

DecoderBackendAttemptOrder ResolveDecoderBackendAttemptOrder(RenderBackend renderer,
                                                              StartupDecodeOverride requested)
{
  DecoderBackendAttemptOrder result;
  if (!IsValid(requested))
  {
    result.requestValid = false;
    result.requestCompatible = false;
    result.rejection = RejectionReason::INVALID_PREFERENCE;
    return result;
  }
  if (!IsValid(renderer))
  {
    result.requestCompatible = false;
    result.rejection = renderer == RenderBackend::UNKNOWN ? RejectionReason::RENDERER_NOT_RESOLVED
                                                          : RejectionReason::INVALID_BACKEND;
    return result;
  }

  const auto order = DecoderOrderFor(renderer);
  if (requested == StartupDecodeOverride::AUTO)
  {
    result.orderedBackends.assign(order.begin(), order.end());
    return result;
  }

  if (std::find(order.begin(), order.end(), requested) == order.end())
  {
    result.requestCompatible = false;
    result.rejection = RejectionReason::RENDERER_DECODER_INCOMPATIBLE;
    return result;
  }

  result.orderedBackends.push_back(requested);
  return result;
}

const char* RejectionReasonName(RejectionReason reason) noexcept
{
  switch (reason)
  {
    case RejectionReason::NONE: return "NONE";
    case RejectionReason::UNKNOWN_QUALIFICATION: return "UNKNOWN_QUALIFICATION";
    case RejectionReason::BACKEND_NOT_COMPILED: return "BACKEND_NOT_COMPILED";
    case RejectionReason::BACKEND_UNAVAILABLE: return "BACKEND_UNAVAILABLE";
    case RejectionReason::QUALIFICATION_FAILED: return "QUALIFICATION_FAILED";
    case RejectionReason::BACKEND_IDENTITY_MISMATCH: return "BACKEND_IDENTITY_MISMATCH";
    case RejectionReason::SOFTWARE_RENDERING_ONLY: return "SOFTWARE_RENDERING_ONLY";
    case RejectionReason::RENDERER_DECODER_INCOMPATIBLE:
      return "RENDERER_DECODER_INCOMPATIBLE";
    case RejectionReason::STREAM_REQUIREMENTS_UNSUPPORTED:
      return "STREAM_REQUIREMENTS_UNSUPPORTED";
    case RejectionReason::RESOURCE_INCOMPATIBLE: return "RESOURCE_INCOMPATIBLE";
    case RejectionReason::PROCESSING_REQUIREMENTS_UNSUPPORTED:
      return "PROCESSING_REQUIREMENTS_UNSUPPORTED";
    case RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE:
      return "TEMPORARY_RESOURCE_UNAVAILABLE";
    case RejectionReason::DUPLICATE_CAPABILITY: return "DUPLICATE_CAPABILITY";
    case RejectionReason::INVALID_BACKEND: return "INVALID_BACKEND";
    case RejectionReason::INVALID_PREFERENCE: return "INVALID_PREFERENCE";
    case RejectionReason::RENDERER_NOT_RESOLVED: return "RENDERER_NOT_RESOLVED";
    case RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED:
      return "GRAPHICS_SESSION_NOT_COMMITTED";
    case RejectionReason::GRAPHICS_SESSION_STALE: return "GRAPHICS_SESSION_STALE";
    case RejectionReason::NOT_REQUESTED: return "NOT_REQUESTED";
  }
  return "UNKNOWN_QUALIFICATION";
}

DecoderSelectionResult ResolveDecoderSelection(const RendererSelectionResult& rendererSelection,
                                               RenderBackend renderer,
                                               StartupDecodeOverride requested,
                                               const std::vector<DecoderCapability>& capabilities)
{
  DecoderSelectionResult result;
  result.renderer = renderer;
  result.requested = requested;
  if (!IsValid(requested))
  {
    result.requestValid = false;
    result.requestRejection = RejectionReason::INVALID_PREFERENCE;
    return result;
  }
  if (!IsValid(renderer))
  {
    result.requestCanBeSatisfied = false;
    result.requestRejection = renderer == RenderBackend::UNKNOWN
                                  ? RejectionReason::RENDERER_NOT_RESOLVED
                                  : RejectionReason::INVALID_BACKEND;
    return result;
  }
  if (!rendererSelection.requestCanBeSatisfied ||
      std::find(rendererSelection.orderedEligibleCandidates.begin(),
                rendererSelection.orderedEligibleCandidates.end(),
                renderer) == rendererSelection.orderedEligibleCandidates.end())
  {
    result.requestCanBeSatisfied = false;
    result.requestRejection = RejectionReason::RENDERER_NOT_RESOLVED;
    return result;
  }

  const bool automatic = requested == StartupDecodeOverride::AUTO;
  const auto order = DecoderOrderFor(renderer);
  const auto selected = requested;
  const auto topRanked = automatic ? order.front() : selected;
  const auto isAllowed = [automatic, selected](StartupDecodeOverride backend)
  { return automatic || backend == selected; };

  std::vector<StartupDecodeOverride> decisionOrder;
  decisionOrder.reserve(ALL_DECODERS.size());
  if (renderer == RenderBackend::OPENGL)
    decisionOrder.emplace_back(StartupDecodeOverride::VULKAN);
  decisionOrder.insert(decisionOrder.end(), order.begin(), order.end());

  for (const auto backend : decisionOrder)
  {
    RejectionReason reason = RejectionReason::NONE;
    bool eligible = false;
    if (!isAllowed(backend))
    {
      reason = RejectionReason::NOT_REQUESTED;
    }
    else if (backend == StartupDecodeOverride::VULKAN && renderer == RenderBackend::OPENGL)
    {
      reason = RejectionReason::RENDERER_DECODER_INCOMPATIBLE;
    }
    else
    {
      const auto assessment = FindAssessment(
          capabilities, backend, [](const DecoderCapability& c) { return c.backend; },
          [](const DecoderCapability& c) { return c.state; });
      if (assessment.duplicate)
      {
        reason = RejectionReason::DUPLICATE_CAPABILITY;
      }
      else if (assessment.state != CapabilityState::QUALIFIED)
      {
        reason = ToReason(assessment.state);
      }
      else
      {
        const auto compatibility = FindAssessment(
            capabilities, backend, [](const DecoderCapability& c) { return c.backend; },
            [renderer](const DecoderCapability& c) { return CompatibilityFor(c, renderer); });
        if (compatibility.duplicate)
          reason = RejectionReason::DUPLICATE_CAPABILITY;
        else
        {
          reason = ToReason(compatibility.state);
          eligible = compatibility.state == CapabilityState::QUALIFIED;
        }
      }
    }

    result.decisions.push_back({backend, eligible, eligible ? RejectionReason::NONE : reason});
    if (eligible)
      result.orderedEligibleCandidates.push_back(backend);
    if (backend == topRanked && reason == RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE)
      result.preferredCandidateTemporarilyUnavailable = true;
  }

  result.requestCanBeSatisfied = !result.orderedEligibleCandidates.empty();
  if (!result.requestCanBeSatisfied)
  {
    const auto requestedDecision =
        std::find_if(result.decisions.begin(), result.decisions.end(),
                     [topRanked](const auto& decision) { return decision.backend == topRanked; });
    if (requestedDecision != result.decisions.end())
      result.requestRejection = requestedDecision->reason;
  }

  // Invalid candidate identities never become candidates. Add them in stable numeric order.
  std::vector<StartupDecodeOverride> invalidBackends;
  for (const auto& capability : capabilities)
    if (!IsValidDecoderBackend(capability.backend))
      invalidBackends.push_back(capability.backend);
  std::sort(invalidBackends.begin(), invalidBackends.end(),
            [](auto lhs, auto rhs)
            {
              return static_cast<std::underlying_type_t<StartupDecodeOverride>>(lhs) <
                     static_cast<std::underlying_type_t<StartupDecodeOverride>>(rhs);
            });
  for (const auto backend : invalidBackends)
    result.decisions.push_back({backend, false, RejectionReason::INVALID_BACKEND});

  return result;
}

DecoderAttemptOrderResult ResolveProvisionalDecoderAttemptOrder(
    const KODI::RENDERING::CGraphicsSessionAuthority& graphicsSession,
    StartupDecodeOverride requested,
    const std::vector<DecoderPreparationCapability>& capabilities)
{
  DecoderAttemptOrderResult result;
  result.requested = requested;
  if (!IsValid(requested))
  {
    result.requestValid = false;
    result.requestRejection = RejectionReason::INVALID_PREFERENCE;
    return result;
  }

  result.graphicsSession = graphicsSession.Snapshot();
  if (!result.graphicsSession)
  {
    result.requestCanBeSatisfied = false;
    result.requestRejection = RejectionReason::GRAPHICS_SESSION_NOT_COMMITTED;
    return result;
  }

  result.renderer = result.graphicsSession->Backend();
  result.sessionValid = IsValid(result.renderer) && result.graphicsSession->IsActive();
  if (!result.sessionValid)
  {
    result.requestCanBeSatisfied = false;
    result.requestRejection = RejectionReason::GRAPHICS_SESSION_STALE;
    return result;
  }

  const auto order = DecoderOrderFor(result.renderer);
  const bool automatic = requested == StartupDecodeOverride::AUTO;
  const StartupDecodeOverride topRanked = automatic ? order.front() : requested;
  std::vector<StartupDecodeOverride> decisionOrder;
  decisionOrder.reserve(ALL_DECODERS.size());
  if (result.renderer == RenderBackend::OPENGL)
    decisionOrder.emplace_back(StartupDecodeOverride::VULKAN);
  decisionOrder.insert(decisionOrder.end(), order.begin(), order.end());

  for (const auto backend : decisionOrder)
  {
    DecoderPreparationDecision decision;
    decision.backend = backend;
    if (!automatic && backend != requested)
    {
      decision.reason = RejectionReason::NOT_REQUESTED;
      result.decisions.push_back(decision);
      continue;
    }

    if (backend == StartupDecodeOverride::VULKAN && result.renderer == RenderBackend::OPENGL)
    {
      decision.reason = RejectionReason::RENDERER_DECODER_INCOMPATIBLE;
      result.decisions.push_back(decision);
      continue;
    }

    const DecoderPreparationCapability* evidence = nullptr;
    bool duplicate = false;
    for (const auto& candidate : capabilities)
    {
      if (candidate.backend != backend)
        continue;
      if (evidence)
      {
        duplicate = true;
        continue;
      }
      evidence = &candidate;
    }

    if (duplicate)
    {
      decision.reason = RejectionReason::DUPLICATE_CAPABILITY;
      result.decisions.push_back(decision);
      continue;
    }
    if (!evidence)
    {
      decision.reason = RejectionReason::UNKNOWN_QUALIFICATION;
      result.decisions.push_back(decision);
      continue;
    }

    const std::array knownMandatoryFacts{evidence->compiledAndRegistered,
                                         evidence->operationalAvailability,
                                         evidence->streamRequirements};
    const auto firstUnknownOrFailure = std::find_if(
        knownMandatoryFacts.begin(), knownMandatoryFacts.end(),
        [](CapabilityState state) { return state != CapabilityState::QUALIFIED; });
    if (firstUnknownOrFailure != knownMandatoryFacts.end())
    {
      decision.reason = ToReason(*firstUnknownOrFailure);
      result.decisions.push_back(decision);
      if (backend == topRanked &&
          decision.reason == RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE)
        result.preferredCandidateTemporarilyUnavailable = true;
      continue;
    }

    const bool processingEvidenceAllowsPreparation =
        evidence->mandatoryProcessing == CapabilityState::QUALIFIED ||
        evidence->mandatoryProcessing == CapabilityState::NOT_REQUIRED ||
        evidence->mandatoryProcessing == CapabilityState::SHARED_PATH_AVAILABLE ||
        evidence->mandatoryProcessing ==
            CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING;
    if (!processingEvidenceAllowsPreparation)
    {
      decision.reason = ToReason(evidence->mandatoryProcessing);
      result.decisions.push_back(decision);
      if (backend == topRanked &&
          decision.reason == RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE)
        result.preferredCandidateTemporarilyUnavailable = true;
      continue;
    }

    if (evidence->rendererResourceCompatibility != CapabilityState::QUALIFIED &&
        evidence->rendererResourceCompatibility != CapabilityState::UNKNOWN)
    {
      decision.reason = ToReason(evidence->rendererResourceCompatibility);
      result.decisions.push_back(decision);
      if (backend == topRanked &&
          decision.reason == RejectionReason::TEMPORARY_RESOURCE_UNAVAILABLE)
        result.preferredCandidateTemporarilyUnavailable = true;
      continue;
    }

    decision.eligibility = DecoderPreparationEligibility::PROVISIONAL_ELIGIBLE;
    decision.reason = RejectionReason::NONE;
    decision.rendererResourceEvidencePending =
        evidence->rendererResourceCompatibility == CapabilityState::UNKNOWN;
    decision.mandatoryProcessingEvidencePending =
        evidence->mandatoryProcessing ==
        CapabilityState::PROVISIONAL_PRIMARY_PROCESSING_PENDING;
    result.decisions.push_back(decision);
    result.orderedProvisionalCandidates.push_back(backend);
  }

  // Invalid identities never become candidates and are appended in stable numeric order.
  std::vector<StartupDecodeOverride> invalidBackends;
  for (const auto& capability : capabilities)
    if (!IsValidDecoderBackend(capability.backend))
      invalidBackends.push_back(capability.backend);
  std::sort(invalidBackends.begin(), invalidBackends.end(),
            [](auto lhs, auto rhs)
            {
              return static_cast<std::underlying_type_t<StartupDecodeOverride>>(lhs) <
                     static_cast<std::underlying_type_t<StartupDecodeOverride>>(rhs);
            });
  for (const auto backend : invalidBackends)
    result.decisions.push_back({backend, DecoderPreparationEligibility::INELIGIBLE,
                                RejectionReason::INVALID_BACKEND, false});

  result.requestCanBeSatisfied = !result.orderedProvisionalCandidates.empty();
  if (!result.requestCanBeSatisfied)
  {
    const auto requestedDecision =
        std::find_if(result.decisions.begin(), result.decisions.end(),
                     [topRanked](const auto& decision) { return decision.backend == topRanked; });
    result.requestRejection = requestedDecision == result.decisions.end()
                                  ? RejectionReason::UNKNOWN_QUALIFICATION
                                  : requestedDecision->reason;
  }

  // A shutdown racing resolution revokes the whole order. Consumers also revalidate before use.
  if (!graphicsSession.IsCurrent(*result.graphicsSession))
  {
    result.sessionValid = false;
    result.requestCanBeSatisfied = false;
    result.requestRejection = RejectionReason::GRAPHICS_SESSION_STALE;
    result.orderedProvisionalCandidates.clear();
    for (auto& decision : result.decisions)
    {
      if (decision.eligibility == DecoderPreparationEligibility::PROVISIONAL_ELIGIBLE)
      {
        decision.eligibility = DecoderPreparationEligibility::INELIGIBLE;
        decision.reason = RejectionReason::GRAPHICS_SESSION_STALE;
        decision.rendererResourceEvidencePending = false;
      }
    }
  }
  return result;
}

} // namespace KODI::VIDEO::SELECTION
